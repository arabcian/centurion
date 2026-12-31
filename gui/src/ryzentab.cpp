#include "operationevents.h"
#include "smartwatch.h"
#include "presetstorage.h"
#include "consolelog.h"
#include "unlock.h"
#include "mainwindow.h"
#include "scenes.h"
#include "navigationtargets.h"
#include <algorithm>
#include <memory>
#include <QFontMetrics>
#include "cosearchdialog.h"
#include "ryzentab.h"
#include "refreshrate.h"
#include "onscreen.h"
#include "smutelemetrytab.h"
#include "slotmap.h"
#include "profilediff.h"
#include "ryzenprofilediff.h"
#include "cpustress.h"
#include "cpustressbox.h"
#include "trialbar.h"
#include <QShowEvent>
#include "platformprofile.h"
#include "privileged.h"
#include "sysinfo.h"
#include "theme.h"
#include "experimentalui.h"
#include "telemetryreadout.h"
#include "pageparts.h"
#include "curvefit.h"
#include "ryzenadvanced.h"
#include "ryzenverification.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QCoreApplication>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <QTimer>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QIntValidator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSpinBox>
#include <QVariant>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSet>
#include <QStandardPaths>
#include <QStyle>
#include <QTabBar>
#include <QStackedWidget>
#include <QTabWidget>
#include <QGridLayout>
#include <QVBoxLayout>
#include <climits>
#include <ctime>
#include <numeric>
#include <utility>

static constexpr int SLOTS_PER_CCD = 8, CCD_FALLBACK = 2;
static const int CO_MIN = ryzen::coFloor();
static constexpr int CO_MAX = 20;
static constexpr int PKEXEC_TIMEOUT_MS = 300000;  // covers reading/typing the polkit prompt
static constexpr int MONITOR_MS = 1000;
static constexpr double LIMIT_PCT = 95.0;  // a limit counts as holding the CPU at this share of it
static constexpr int COLS = 7;  // Slot, Offset, Disable, CPPC, MHz, V, W

#ifdef CENTURION_HOME_TEST
QString ryzenTestDriver = QStringLiteral("/sys/kernel/ryzen_smu_drv/codename");
static const QString &SMU_DRIVER = ryzenTestDriver;
#else
static const QString SMU_DRIVER = QStringLiteral("/sys/kernel/ryzen_smu_drv/codename");
#endif

static QString helperPath() { return privileged::helperPath(QStringLiteral("ryzen-co-helper")); }

// Whether a core's list position is its SMU slot on this CCD. An offline CPU cannot shift a CCD that still
// lists all its cores (SMT off), and a parked CCD shows no telemetry.
static bool slotsMapped(const ryzen::Layout &layout, int ccd) {
    if (layout.parked.contains(ccd)) return true;
    ryzen::Layout one;
    one.cores[ccd] = layout.cores.value(ccd);
    one.smuSlots[ccd] = layout.smuSlots.value(ccd);
    if (one.cores[ccd].size() != SLOTS_PER_CCD) one.offline = layout.offline;
    return ryzen::slotMappingProblem(one).isEmpty();
}

// The OS CPUs behind SMU slot `slot` of CCD `ccd`, for tooltips and the setting search.
static QString slotHint(const ryzen::Layout &layout, int ccd, int slot) {
    const auto detected = slotsMapped(layout, ccd) ? layout.cores.value(ccd) : QList<ryzen::PhysCore>();
    const ryzen::PhysCore *pc = slot < detected.size() ? &detected[slot] : nullptr;
    QStringList cpus;
    if (pc) for (int c : pc->cpus) cpus << QString::number(c);
    return pc ? QStringLiteral("OS CPU%1 %2").arg(cpus.size() == 1 ? "" : "s", cpus.join(", "))
              : QStringLiteral("OS CPU mapping unknown (topology mismatch)");
}

bool ryzen::confirmExtreme(QWidget *parent, int mostNegative) {
    if (mostNegative >= ExtremeThreshold) return true;
    return QMessageBox::warning(parent, QObject::tr("Confirm aggressive Curve Optimizer offsets"),
        QObject::tr("This operation allows an offset of %1. Offsets below %2 can cause computation errors, freezes or reboots. Apply these offsets?")
            .arg(mostNegative).arg(ExtremeThreshold),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

// ── topology ────────────────────────────────────────────────────────────────

static QList<int> expandCpuList(const QString &s) {
    QList<int> out;
    for (const QString &part : s.split(',', Qt::SkipEmptyParts)) {
        const QStringList lh = part.trimmed().split('-');
        bool a = false, b = true;
        int lo = lh.value(0).toInt(&a), hi = lh.size() > 1 ? lh[1].toInt(&b) : lo;
        if (a && b && hi >= lo && hi - lo < 4096) for (int i = lo; i <= hi; ++i) out << i;
    }
    return out;
}

// Stable identity of an L3 domain: cache/index3/id (derived from the APIC ID, i.e. the
// physical die position) plus its size. Independent of which CPUs happen to be online and of
// every Optimizations knob (x3d_mode, EPP, boost... change CPPC/frequency, never the APIC ID).
struct L3Info { int id = -1, kib = 0; };
static L3Info l3Info(const QString &cpuDir) {
    const QDir cache(cpuDir + "/cache");
    for (const QString &idx : cache.entryList({"index*"}, QDir::Dirs, QDir::Name))
        if (pp::readText(cache.filePath(idx) + "/level") == QStringLiteral("3")) {
            bool ok = false;
            L3Info li;
            const int v = pp::readText(cache.filePath(idx) + "/id").value_or(QString()).toInt(&ok);
            if (ok) li.id = v;
            QString sz = pp::readText(cache.filePath(idx) + "/size").value_or(QString());
            const int mul = sz.endsWith('M') ? 1024 : 1;
            if (sz.endsWith('K') || sz.endsWith('M')) sz.chop(1);
            li.kib = sz.toInt() * mul;
            return li;
        }
    return {};
}

// Per-boot record of each CPU's L3 identity. An offline CPU (parked CCD, SMT off, mid hot-plug)
// has no cache/ directory, so without this a GUI started while a CCD is parked could only order
// CCDs by CPU number, which is not the SMU's die order. Kept in the user's runtime dir (tmpfs)
// and tied to boot_id, since APIC IDs are only fixed for one boot.
static QString topoCachePath() {
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    return dir.isEmpty() ? QString() : dir + QStringLiteral("/centurion-cpu-l3.json");
}
static QString bootId() { return pp::readText(QStringLiteral("/proc/sys/kernel/random/boot_id")).value_or(QString()); }

static QMap<int, L3Info> loadTopoCache() {
    QMap<int, L3Info> out;
    QFile f(topoCachePath());
    if (topoCachePath().isEmpty() || !f.open(QIODevice::ReadOnly) || f.size() > 65536) return out;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    if (bootId().isEmpty() || o.value("boot_id").toString() != bootId()) return out;
    const QJsonObject cpus = o.value("cpus").toObject();
    for (auto it = cpus.begin(); it != cpus.end(); ++it) {
        bool ok = false;
        const int n = it.key().toInt(&ok);
        const QJsonArray a = it.value().toArray();
        if (ok && a.size() == 2 && a[0].toInt(-1) >= 0) out[n] = {a[0].toInt(), a[1].toInt()};
    }
    return out;
}

static void saveTopoCache(const QMap<int, L3Info> &m) {
    if (topoCachePath().isEmpty() || bootId().isEmpty()) return;
    QJsonObject cpus;
    for (auto it = m.cbegin(); it != m.cend(); ++it) cpus[QString::number(it.key())] = QJsonArray{it->id, it->kib};
    QSaveFile f(topoCachePath());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(QJsonObject{{"boot_id", bootId()}, {"cpus", cpus}}).toJson(QJsonDocument::Compact));
    f.commit();
}

static std::optional<QString> l3Shared(const QString &cpuDir) {
    const QDir cache(cpuDir + "/cache");
    for (const QString &idx : cache.entryList({"index*"}, QDir::Dirs, QDir::Name))
        if (pp::readText(cache.filePath(idx) + "/level") == QStringLiteral("3"))
            return pp::readText(cache.filePath(idx) + "/shared_cpu_list");
    return std::nullopt;
}

QList<int> ryzen::parkedCpus() {
    // Written by tune-helper (root) when it parks a CCD; valid while all its CPUs are offline.
    QFile f(QStringLiteral("/run/centurion/tune/ccd-park.json"));
    if (!f.open(QIODevice::ReadOnly) || f.size() > 4096) return {};
    QList<int> cpus;
    for (const auto &v : QJsonDocument::fromJson(f.readAll()).object().value("cpus").toArray()) cpus << v.toInt();
    const QList<int> online = expandCpuList(pp::readText(QStringLiteral("/sys/devices/system/cpu/online")).value_or(QString()));
    if (cpus.isEmpty() || std::any_of(cpus.begin(), cpus.end(), [&](int c) { return online.contains(c); })) return {};
    std::sort(cpus.begin(), cpus.end());
    return cpus;
}

static std::pair<int, int> cpuFamilyModel() {
    static const std::pair<int, int> id = [] {
        QFile f(QStringLiteral("/proc/cpuinfo"));
        if (!f.open(QIODevice::ReadOnly)) return std::pair(0, 0);
        int family = -1, model = -1;
        // The first processor block is enough: every core of a CPU has the same family and model.
        for (const QByteArray &line : f.read(64 * 1024).split('\n')) {
            const int colon = line.indexOf(':');
            if (colon < 0) continue;
            const QByteArray key = line.left(colon).trimmed(), value = line.mid(colon + 1).trimmed();
            if (key == "cpu family" && family < 0) family = value.toInt();
            else if (key == "model" && model < 0) model = value.toInt();
            if (family >= 0 && model >= 0) break;
        }
        return std::pair(family, model);
    }();
    return id;
}

int ryzen::coFloor() { return coFloorFor(cpuFamilyModel().first, cpuFamilyModel().second); }
bool ryzen::perCoreSupported() { return perCoreSupportedFor(cpuFamilyModel().first, cpuFamilyModel().second); }

static QMap<int, QList<int>> smuSlots;
void ryzen::rememberSmuSlots(const QMap<int, QList<int>> &slots) { smuSlots = slots; }

ryzen::Layout ryzen::detect() {
    Layout out;
    out.smuSlots = smuSlots;
    const QDir sys(QStringLiteral("/sys/devices/system/cpu"));
    // Online CPUs only, and L3 lists that overlap are one CCD: during hot-plug
    // one CPU can still report "0-7,16-23" and its neighbour "0-7" for the
    // same L3 (same merge rule as tune.rs group_l3).
    const QList<int> online = expandCpuList(pp::readText(sys.filePath("online")).value_or(QString()));
    auto isOnline = [&](int c) { return online.isEmpty() || online.contains(c); };
    QList<QList<int>> groups;
    QMap<int, L3Info> info = loadTopoCache();  // cpu -> L3 identity (live values override the record)
    bool dirty = false;
    for (const QString &c : sys.entryList({"cpu[0-9]*"}, QDir::Dirs)) {
        const int n = c.mid(3).toInt();
        if (!isOnline(n)) continue;
        const auto s = l3Shared(sys.filePath(c));
        if (!s) continue;
        if (const L3Info li = l3Info(sys.filePath(c)); li.id >= 0 && (info.value(n).id != li.id || info.value(n).kib != li.kib)) {
            info[n] = li;
            dirty = true;
        }
        QList<int> g;
        for (int x : expandCpuList(*s)) if (isOnline(x) && !g.contains(x)) g << x;
        if (!g.contains(n)) g << n;
        for (int i = groups.size() - 1; i >= 0; --i) {
            if (std::none_of(groups[i].begin(), groups[i].end(), [&](int x) { return g.contains(x); })) continue;
            for (int x : groups[i]) if (!g.contains(x)) g << x;
            groups.removeAt(i);
        }
        std::sort(g.begin(), g.end());
        groups << g;
    }
    // A parked CCD has no online CPU, so sysfs no longer lists it: add it back
    // from the park record so it keeps its slot in the grid (shown greyed out).
    const QList<int> parked = parkedCpus();
    if (!parked.isEmpty() && std::none_of(groups.begin(), groups.end(), [&](const QList<int> &g) {
            return std::any_of(parked.begin(), parked.end(), [&](int c) { return g.contains(c); }); }))
        groups << parked;
    if (dirty) saveTopoCache(info);
    // Present CPUs that are offline without belonging to the parked CCD: their cores are missing from
    // the lists below, which shifts every later core's position (= its assumed SMU slot).
    if (!online.isEmpty())
        for (int c : expandCpuList(pp::readText(sys.filePath("present")).value_or(QString())))
            if (!online.contains(c) && !parked.contains(c)) out.offline << c;
    // Order by L3 id (the die order the SMU's CO slots follow). Offline CPUs take their id from
    // the per-boot record, so a parked CCD keeps its place even in a freshly started GUI.
    auto keyOf = [&](const QList<int> &g) {
        for (int c : g) if (info.value(c).id >= 0) return info.value(c).id;
        return -1;
    };
    const bool haveIds = std::all_of(groups.begin(), groups.end(), [&](const QList<int> &g) { return keyOf(g) >= 0; });
    // Remember the L3-id order (by each CCD's lowest CPU, which survives SMT/park) and reuse it
    // whenever ids are unreadable (hot-plug transition), instead of flipping to CPU-number order.
    static thread_local QList<int> stableOrder;
    auto known = [&] {
        if (stableOrder.size() != groups.size()) return false;
        return std::all_of(groups.begin(), groups.end(), [&](const QList<int> &g) { return stableOrder.contains(g.first()); });
    };
    std::sort(groups.begin(), groups.end(), [&](const QList<int> &a, const QList<int> &b) {
        if (haveIds) return keyOf(a) < keyOf(b);
        if (known()) return stableOrder.indexOf(a.first()) < stableOrder.indexOf(b.first());
        return a.first() < b.first(); });
    if (haveIds) { stableOrder.clear(); for (const auto &g : groups) stableOrder << g.first(); }
    out.ccdCount = groups.size();
    for (int ccd = 0; ccd < groups.size(); ++ccd) {
        int kib = 0;
        for (int c : groups[ccd]) kib = std::max(kib, info.value(c).kib);
        if (kib > 0) out.l3Kib[ccd] = kib;
    }
    for (int ccd = 0; ccd < groups.size(); ++ccd) {
        if (groups[ccd] != parked) continue;
        // Offline CPUs have no topology/: pair thread i with i + n/2 when the die has SMT.
        out.parked.insert(ccd);
        const int n = parked.size(), cores = n > SLOTS_PER_CCD ? n / 2 : n;
        for (int i = 0; i < cores; ++i)
            out.cores[ccd].append({n > SLOTS_PER_CCD ? QList<int>{parked[i], parked[i + cores]} : QList<int>{parked[i]}, std::nullopt, std::nullopt});
    }
    for (int ccd = 0; ccd < groups.size(); ++ccd) {
        if (out.parked.contains(ccd)) continue;
        // Physical core = its online SMT siblings; offline siblings (SMT off)
        // must not become extra "cores" and shift the slot numbering.
        QList<QList<int>> phys;
        for (int cpu : groups[ccd]) {
            if (std::any_of(phys.begin(), phys.end(), [&](const QList<int> &p) { return p.contains(cpu); })) continue;
            const QString t = sys.filePath(QStringLiteral("cpu%1/topology/").arg(cpu));
            QList<int> sib;
            for (int x : expandCpuList(pp::readText(t + "core_cpus_list").value_or(
                         pp::readText(t + "thread_siblings_list").value_or(QString::number(cpu)))))
                if (groups[ccd].contains(x)) sib << x;
            if (!sib.contains(cpu)) sib << cpu;
            std::sort(sib.begin(), sib.end());
            phys << sib;
        }
        for (const QList<int> &cpus : phys) {
            bool ok = false;
            int hp = pp::readText(sys.filePath(QStringLiteral("cpu%1/acpi_cppc/highest_perf").arg(cpus.first())))
                         .value_or(QString()).toInt(&ok);
            bool idOk = false;
            const int coreId = pp::readText(sys.filePath(QStringLiteral("cpu%1/topology/core_id").arg(cpus.first()))).value_or(QString()).toInt(&idOk);
            out.cores[ccd].append({cpus, ok ? std::optional(hp) : std::nullopt, idOk ? std::optional(coreId) : std::nullopt});
        }
    }
    return out;
}

QString ryzen::slotMappingProblem(const Layout &layout) {
    std::vector<slotmap::CoreIds> ccds;
    std::vector<std::vector<int>> smu;
    for (auto it = layout.cores.cbegin(); it != layout.cores.cend(); ++it) {
        if (layout.parked.contains(it.key())) continue;
        slotmap::CoreIds ids;
        for (const PhysCore &c : it.value()) ids.push_back(c.coreId);
        ccds.push_back(std::move(ids));
        const QList<int> answered = layout.smuSlots.value(it.key());
        smu.emplace_back(answered.cbegin(), answered.cend());
    }
    return QString::fromStdString(slotmap::problem(ccds, std::vector<int>(layout.offline.cbegin(), layout.offline.cend()), smu));
}

QString ryzen::profilesDir() {
    // Same location as the standalone applet so existing profiles carry over.
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) +
           QStringLiteral("/ryzen-curve-optimizer/profiles");
}

// ── UI ──────────────────────────────────────────────────────────────────────

static QGroupBox *box(const QString &title, const char *objName) {
    auto *b = new QGroupBox(title);
    b->setObjectName(QString::fromLatin1(objName));
    return b;
}

namespace {
// A strip that stays in place between a tab row and its pages, whichever page is shown: the pages' stack keeps the
// room free at its top.
class PagesHeader final : public QWidget {
public:
    /// These tiles grow with the height of the whole page, which is the same on every tab; the pages' stack is not.
    void setTiles(pageparts::ReadingTiles *tiles) { tiles_ = tiles; }
    explicit PagesHeader(QTabWidget *tabs)
        : QWidget(tabs->findChild<QStackedWidget *>(QStringLiteral("qt_tabwidget_stackedwidget"), Qt::FindDirectChildrenOnly)) {
        if (parentWidget()) parentWidget()->installEventFilter(this);
        page_ = tabs->parentWidget();
    }
protected:
    bool event(QEvent *e) override {
        const bool done = QWidget::event(e);
        if (e->type() == QEvent::LayoutRequest) place();
        return done;
    }
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Show) place();
        return false;
    }
private:
    void place() {
        QWidget *stack = parentWidget();
        if (!stack || !layout()) return;
        const int wide = stack->width();
        if (tiles_ && page_) tiles_->setTall(curvefit::tile(tiles_->floorTall(), page_->height(), tiles_->tileRows()));
        const int tall = layout()->hasHeightForWidth() ? layout()->totalHeightForWidth(wide) : layout()->totalSizeHint().height();
        setGeometry(0, 0, wide, tall);
        if (stack->contentsMargins().top() != tall) stack->setContentsMargins(0, tall, 0, 0);
    }
    pageparts::ReadingTiles *tiles_ = nullptr;
    QWidget *page_ = nullptr;
};
}

RyzenTab::RyzenTab(QWidget *parent) : QWidget(parent), layout_(ryzen::detect()) {
    ccdCount_ = layout_.ccdCount ? layout_.ccdCount : CCD_FALLBACK;
    if (qEnvironmentVariableIsSet("CENTURION_RYZEN_CCDS")) ccdCount_ = qEnvironmentVariableIntValue("CENTURION_RYZEN_CCDS");  // dev only
    profilesReady_ = QDir().mkpath(ryzen::profilesDir());

    QList<int> mismatch;
    for (int c = 0; c < ccdCount_; ++c)
        if (layout_.cores.contains(c) && layout_.cores[c].size() != SLOTS_PER_CCD) mismatch << c;

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *tabs = new QTabWidget;
    outer->addWidget(tabs);
    curveControls_ = new QWidget;
    auto *curveScroll = new QScrollArea;
    if (theme::experimentalEnabled()) pageparts::even(curveScroll);
    curveScroll->setFrameShape(QFrame::NoFrame);
    curveScroll->setWidgetResizable(true);
    curveScroll->setWidget(curveControls_);
    if (theme::experimentalEnabled()) {  // the page scrolls over its action bar
        curvePage_ = new QWidget;
        auto *column = new QVBoxLayout(curvePage_);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(theme::GAP_S);
        column->addWidget(curveScroll, 1);
        tabs->addTab(curvePage_, tr("Curve Optimizer"));
    } else {
        tabs->addTab(curveScroll, tr("Curve Optimizer"));
    }

    // Classic: the Curve Optimizer monitor runs only while its own page is shown, not behind SMU Telemetry.
    connect(tabs, &QTabWidget::currentChanged, this, [this] { QTimer::singleShot(0, this, &RyzenTab::updateCurveMonitor); });
    auto *root = new QVBoxLayout(curveControls_);
    trial_ = new TrialBar(QStringLiteral("ryzen/trial"), TrialBar::Mode::Helper);
    if (!theme::experimentalEnabled()) root->addWidget(trial_);  // else beside Reset, below
    const auto driver = pp::readText(QStringLiteral("/sys/kernel/ryzen_smu_drv/codename")).value_or(QString());
    advanced_ = new RyzenAdvanced(tabs,outer,driver,[this](QJsonObject request,RyzenAdvanced::Reply reply) {
        privileged::runUntilExit(helperPath(),request,advanced_,[reply](const privileged::Result &r) {
            reply(r.json,r.ok() ? QString() : r.message());
        },120000);
    },[this]{
        auto *main = qobject_cast<MainWindow *>(window());
        return busy_ || trial_->running() || privileged::coSearchActive() ||
            (main && main->scenes() && main->scenes()->busy());
    },
        []{return unlock::Manager::instance().writeSession();},
        []{return pp::currentProfile(pp::Watcher::instance().handler()).value_or(QString());},
        theme::experimentalEnabled());
    // RyzenAdvanced inserts Curve Shaper / iGPU and PBO / DPTC after Curve Optimizer (one page in the Experimental UI).
    // Keep the monitoring pages at the end.
    auto *smu = new SmuTelemetryTab;
    tabs->addTab(smu, tr("SMU Telemetry"));
    auto *raw = smu->rawView();
    tabs->addTab(raw, tr("Raw PM Table"));
    if (theme::experimentalEnabled())
        theme::bindPresentation(tabs, [tabs] {
            const char *const pictures[] = {"offset", "shaper", "pulse", "table"};
            for (int i = 0; i < tabs->count() && i < 4; ++i) tabs->setTabIcon(i, glyphs::icon(QString::fromLatin1(pictures[i])));
        });
    connect(&operations::events(), &operations::Events::changed, advanced_, &RyzenAdvanced::retryPending, Qt::QueuedConnection);
    auto &watcher=pp::Watcher::instance();
    advanced_->setMode(watcher.current().value_or(QString()));
    connect(&watcher,&pp::Watcher::changed,advanced_,&RyzenAdvanced::setMode);
    connect(advanced_,&RyzenAdvanced::activityChanged,this,[]{operations::notifyChanged();});
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(theme::experimentalEnabled() ? theme::GAP_S : 6);

    auto *noticeBox = box(tr("Notice"), "box_yellow");
    auto *noticeLayout = new QVBoxLayout(noticeBox);
    if (!mismatch.isEmpty()) {
        QStringList d;
        for (int c : mismatch) d << QStringLiteral("CCD%1: %2/%3 cores").arg(c).arg(layout_.cores[c].size()).arg(SLOTS_PER_CCD);
        auto *t = new QLabel(tr("Detected a partially populated CCD (%1). SMU slot IDs can differ from OS core IDs. "
                                "Live CO fills only the slots confirmed by the SMU. A slot with Disable checked is not sent; its offset returns to 0.")
                             .arg(d.join(", ")));
        t->setWordWrap(true);
        noticeLayout->addWidget(t);
    }
    mapNote_ = new QLabel;  // text and visibility: updateParked()
    mapNote_->setWordWrap(true);
    mapNote_->hide();
    noticeLayout->addWidget(mapNote_);
    noticeBox->setVisible(!mismatch.isEmpty());
    root->addWidget(noticeBox);
    liveNote_ = new QLabel(tr("The fields may differ from the active curve. Click 'Refresh live CO' to read it."));
    liveNote_->setProperty("tone", "warn");
    liveNote_->setWordWrap(true);
    liveNote_->hide();
    root->addWidget(liveNote_);

    const bool experimental = theme::experimentalEnabled();
    // Keep profile management available on every tab, including the monitoring views. Experimental: at both ends
    // of the tab row, choosing and applying at the left, keeping at the right.
    QHBoxLayout *pl = nullptr, *keep = nullptr;
    if (!experimental) {
        auto *profBox = box(tr("Profile"), "box_purple");
        outer->insertWidget(0,profBox);
        pl = keep = new QHBoxLayout(profBox);
    } else {
        tabs->setObjectName(QStringLiteral("ryzenPages"));
        auto *left = new pageparts::Wing, *right = new pageparts::Wing;
        pl = left->row();
        keep = right->row();
        pl->setContentsMargins(theme::GAP_S, 0, 0, 0);
        keep->setContentsMargins(0, 0, theme::GAP_S, 0);
        keep->addStretch(1);
        new pageparts::TabWings(tabs, outer, left, right);
    }
    profileCombo_ = new QComboBox;
    profileCombo_->setToolTip(tr("✓ Saved profile"));
    navigationtargets::mark(profileCombo_, QStringLiteral("ryzen.profile"), QStringLiteral("Curve profile"), QStringLiteral("CO profil"));
    profileCombo_->setMinimumWidth(160);
    auto *bLoad = new QPushButton(tr("Load")), *bSave = new QPushButton(tr("Save")), *bDel = new QPushButton(tr("Delete"));
    bDel->setObjectName("btnDanger");
    connect(bLoad, &QPushButton::clicked, this, [this] { loadProfile(); });
    connect(bSave, &QPushButton::clicked, this, &RyzenTab::saveProfile);
    connect(bDel, &QPushButton::clicked, this, &RyzenTab::deleteProfile);
    pl->addWidget(profileCombo_, 1);
    verified_ = new QLabel;
    verified_->setVisible(false);
    pl->addWidget(verified_);
    connect(profileCombo_, &QComboBox::currentIndexChanged, this, &RyzenTab::updateVerified);
    auto *applySaved = new QPushButton(tr("Apply profile"));
    applySaved->setToolTip(tr("Apply the saved profile. Asks for the unlock PIN while the window is locked.\n"
                               "This applies directly: Trial apply is not used."));
    connect(applySaved, &QPushButton::clicked, this, [this] {
        unlock::Manager::instance().requestUnlockFor(this, [this, name = profileCombo_->currentData().toString()] { applyNamedProfile(name); });
    });
    pl->addWidget(applySaved);
    pl->addWidget(bLoad);
    if (experimental) pl->addStretch(0);
    keep->addWidget(bSave);
    if (!experimental) keep->addWidget(bDel);
    auto *compareProfiles = new QPushButton(tr("Compare…"));
    connect(compareProfiles,&QPushButton::clicked,this,[this] {
        profilediff::show(this,savedProfileNames(),[](const QString &name) -> std::optional<QJsonObject> {
            const auto raw=profilediff::read(ryzen::profilesDir() + '/' + name + ".json");
            return raw?ryzenprofilediff::normalize(*raw):std::nullopt;
        },tr("Compared by recorded CCD / CCX / slot, not by array order. All-core and per-core values are separate. Matching slot numbers do not establish matching physical CPUs or stability."), presetstorage::label);
    });
    keep->addWidget(compareProfiles);
    if (experimental) keep->addWidget(bDel);
    liveCoRefresh_ = new QPushButton(tr("Refresh live CO"));
    liveCoRefresh_->setToolTip(tr("Read the active offsets from the processor."));
    connect(liveCoRefresh_, &QPushButton::clicked, this, &RyzenTab::requestLiveOffsets);

    auto *bReset = new QPushButton(tr("Reset Curve Optimizer"));
    bReset->setObjectName("btnDanger");
    bReset->setProperty("coRecovery",true);
    bReset->setToolTip(tr("Send --set-coall=0: clears the all-core offset AND every per-core offset."));
    connect(bReset, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Reset Curve Optimizer"),
                tr("Clear every Curve Optimizer offset (all-core and per-core) back to 0?"),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
            applyReset();
    });
    // All-core
    auto *acBox = box(experimental ? tr("All-Core Offset") : tr("All-Core Offset  (--set-coall)"), experimental ? "" : "box_yellow");
    glyphs::title(acBox, "offset");
    coall_ = new QLineEdit;
    navigationtargets::mark(coall_, QStringLiteral("ryzen.coall"), QStringLiteral("All-Core Offset"), QStringLiteral("curve optimizer undervolt tüm çekirdek ofset"));
    coall_->setPlaceholderText((theme::experimentalEnabled() ? QStringLiteral("%1…%2") : QStringLiteral("%1 … %2")).arg(CO_MIN).arg(CO_MAX));
    if (!experimental) coall_->setFixedWidth(96);
    coall_->setAlignment(Qt::AlignCenter);
    coall_->setValidator(new QIntValidator(CO_MIN, CO_MAX, coall_));
    trackOffsetEdits(coall_);
    connect(coall_, &QLineEdit::returnPressed, this, [this] { applyAllCore(); });
    auto *acHint = new QLabel(tr("Same offset on every core. Negative = undervolt."));
    acHint->setProperty("role", "muted");
    auto *coSearch = new QPushButton(tr("CO Search…"));
    navigationtargets::mark(coSearch, QStringLiteral("ryzen.search"), QStringLiteral("CO Search"), QStringLiteral("stability kararlılık undervolt arama"));
    coSearch->setToolTip(tr("CO Search (experimental): all-core or per-core offset search with 60-second CPU cycles; "
                            "the curve is reset to stock afterwards and the result saved as a profile."));
    connect(coSearch, &QPushButton::clicked, this, [this] {
        if (auto *open = findChild<CoSearchDialog *>()) { open->showNormal(); open->raise(); open->activateWindow(); return; }
        if (busy_ || trialActive()) { QMessageBox::warning(this, tr("Busy"), tr("Finish the current CPU curve write or trial first.")); return; }
        auto *dialog = new CoSearchDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &QDialog::finished, this, [this] { reloadProfiles(); });
        dialog->show();
    });
    auto *previewAll = new QPushButton(tr("Preview"));
    previewAll->setToolTip(tr("Check the all-core setting without sending an SMU command."));
    connect(previewAll, &QPushButton::clicked, this, [this] { applyAllCore({}, true); });
    auto *bAll = new QPushButton(tr("Apply All-Core"));
    if (!experimental) bAll->setObjectName("btnAccent");  // Experimental: one accent key on the page, Apply Per-Core
    connect(bAll, &QPushButton::clicked, this, [this] { applyAllCore(); });
    if (!experimental) {
        auto *resetBox = box(tr("Global"), "box_grey");
        auto *rl = new QHBoxLayout(resetBox);
        rl->addWidget(liveCoRefresh_);
        rl->addWidget(bReset);
        auto *top = new QHBoxLayout;
        top->setSpacing(root->spacing());
        top->addWidget(resetBox);
        root->addLayout(top);
        auto *al = new QHBoxLayout(acBox);
        al->addWidget(new QLabel(tr("Offset:")));
        al->addWidget(coall_);
        al->addWidget(acHint);
        al->addStretch();
        // The search sits with the all-core controls, as the secondary action.
        for (QPushButton *button : {coSearch, previewAll, bAll}) al->addWidget(button);
        root->addWidget(acBox);
    }

    // Per-core
    // Experimental: no card around the two CCD cards.
    QWidget *coreBox = experimental ? new QWidget : box(tr("Per-Core Offsets  (fixed SMU slot layout)"), "box_green");
    if (experimental) coreBox->setToolTip(tr("Fixed SMU slot layout: a slot number is the hardware's own, not the OS core number."));
    navigationtargets::mark(coreBox, QStringLiteral("ryzen.coper"), QStringLiteral("Per-Core Offsets"), QStringLiteral("CCD SMU core çekirdek ofset"));
    auto *cl = new QVBoxLayout(coreBox);
    cl->setSpacing(5);
    if (experimental) cl->setContentsMargins(0, 0, 0, 0);
    auto *hdr = new QHBoxLayout;
    QWidget *modeBox = experimental ? new QFrame : new QWidget;
    auto *ml = new QHBoxLayout(modeBox);
    ml->setContentsMargins(0, 0, 0, 0);
    auto *rPrimary = new QRadioButton(experimental ? tr("CCD0 only") : tr("CCD0 only (%1 slots)").arg(SLOTS_PER_CCD));
    auto *rAll = rAll_ = new QRadioButton(experimental ? tr("All CCDs") : tr("All CCDs (%1 slots)").arg(ccdCount_ * SLOTS_PER_CCD));
    if (experimental) {
        modeBox->setObjectName(QStringLiteral("segmentRail"));
        ml->setContentsMargins(3, 3, 3, 3);
        ml->setSpacing(2);
        for (auto *choice : {rPrimary, rAll}) choice->setObjectName(QStringLiteral("segment"));
        rAll->setToolTip(tr("All CCDs (%1 slots)").arg(ccdCount_ * SLOTS_PER_CCD));
    }
    rAll->setChecked(true);
    auto *mg = new QButtonGroup(this);
    mg->addButton(rPrimary);
    mg->addButton(rAll);
    connect(rPrimary, &QRadioButton::toggled, this, [this](bool c) { if (c) setCoreMode(false); });
    connect(rAll, &QRadioButton::toggled, this, [this](bool c) { if (c) setCoreMode(true); });
    ml->addWidget(rPrimary);
    ml->addWidget(rAll);
    modeBox->setVisible(ccdCount_ >= 2);
    rPrimary->setToolTip((experimental ? tr("CCD0 only (%1 slots)").arg(SLOTS_PER_CCD) + QLatin1Char('\n') : QString()) + tr("Slots on the other CCDs are not sent; their offsets return to 0."));
    if (!experimental) hdr->addWidget(modeBox);
    coreNote_ = new QLabel;  // updateCoreNote()
    coreNote_->setProperty("tone", "warn");
    coreNote_->hide();
    if (!experimental) {
        hdr->addWidget(coreNote_);
        hdr->addStretch();
    }

    if (experimental) {
        // Eight equal tiles: traces at both ends, the shares of the limits as rings between them.
        using Series = livetiles::Sparkline::Series;
        auto *tiles = new pageparts::ReadingTiles;
        const auto traced = [&](const QString &caption, const QString &tip = {}) {
            auto *trace = pageparts::ReadingTiles::trace(Series::Cpu);
            QLabel *value = tiles->add(caption, trace, tip);
            traces_[value] = trace;
            return value;
        };
        const auto ringed = [&](const QString &key, const QString &caption, const char *const &ink, const QString &tip = {}) {
            auto *ring = limitRings_[key] = new dials::Ring(ink, 50);
            QLabel *value = tiles->add(caption, ring, tip);
            value->setTextFormat(Qt::RichText);
            return value;
        };
        peakClock_ = traced(tr("Peak clock"), tr("Highest effective clock across the displayed cores."));
        packagePower_ = traced(tr("Package power"), tr("Requires VID + power."));
        limitReadings_[QStringLiteral("PPT")] = ringed(QStringLiteral("PPT"), QStringLiteral("PPT"), theme::ACCENT);
        limitReadings_[QStringLiteral("THM")] = ringed(QStringLiteral("THM"), tr("Thermal limit"), theme::WARN);
        boost_ = ringed(QStringLiteral("Boost"), tr("Boost"), theme::OK);
        limitReadings_[QStringLiteral("TDC")] = ringed(QStringLiteral("TDC"), QStringLiteral("TDC"), theme::ACCENT);
        limitReadings_[QStringLiteral("EDC")] = ringed(QStringLiteral("EDC"), QStringLiteral("EDC"), theme::ACCENT);
        tctl_ = traced(QStringLiteral("Tctl"));
        readings_ = new PagesHeader(tabs);
        static_cast<PagesHeader *>(readings_)->setTiles(tiles);
        auto *strip = new QVBoxLayout(readings_);
        strip->setContentsMargins(8, 6, 8, 0);
        strip->setSpacing(theme::GAP_S);
        strip->addWidget(tiles);
        // Without the VID + power monitor the SMU pages' own stream still tells the limits.
        connect(smu, &SmuTelemetryTab::limitsRead, this, [this](const QJsonArray &limits) {
            if (msrOn_->isChecked()) return;
            msr_ = limits.isEmpty() ? QJsonObject() : QJsonObject{{"pm", QJsonObject{{"limits", limits}}}};
            showMsr(msr_);
        });
    }
    auto *monitorBox = experimental ? nullptr : box(tr("Live telemetry"), "box_blue");
    auto *monitor = experimental ? nullptr : new QVBoxLayout(monitorBox);
    auto *readings = experimental ? nullptr : new QHBoxLayout;
    if (!experimental) {
    monitor->setContentsMargins(theme::GAP_XS, 0, theme::GAP_XS, theme::GAP_XS);
    monitor->setSpacing(theme::GAP_XS);
    readings->setSpacing(theme::GAP_S);
    tctl_ = telemetryui::addReading(readings, QStringLiteral("Tctl"), {}, nullptr, "temp");
    boost_ = telemetryui::addReading(readings, tr("Boost"), {}, nullptr, "boost");
    peakClock_ = telemetryui::addReading(readings, tr("Peak clock"),
        tr("Highest effective clock across the displayed cores."), nullptr, "clock");
    packagePower_ = telemetryui::addReading(readings, tr("Package power"),
        tr("Requires VID + power."), nullptr, "power");
    }

    msrOn_ = new QCheckBox(tr("VID + power"));
    msrOn_->setToolTip(tr("Per-core VID (MSR 0xC0010293) and RAPL core/package energy (MSR 0xC001029A/B), the same\n"
                          "registers CoreFreq reads, through the stock msr driver: one root helper per session\n"
                          "(ryzen-co-helper monitor_stream), only while this tab is visible. No CoreFreq module."));
    msrOn_->setChecked(QSettings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) +
                                 QStringLiteral("/centurion/gui.ini"), QSettings::IniFormat).value("ryzen/msr_monitor", false).toBool());
    connect(msrOn_, &QCheckBox::toggled, this, [this](bool on) {
        QSettings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini"),
                  QSettings::IniFormat).setValue("ryzen/msr_monitor", on);
        if (on && monitorShown()) startMsrStream(); else { stopMsrStream(); showMsr({}); }
    });
    recordButton_ = new QPushButton(tr("Record telemetry…"));
    recordButton_->setToolTip(tr("Record VID, power and SMU limits from the visible monitor."));
    connect(recordButton_, &QPushButton::clicked, this, &RyzenTab::toggleRecording);
    if (!experimental) {
    auto *monitorActions = new QVBoxLayout;
    monitorActions->setSpacing(theme::GAP_XS);
    monitorActions->addWidget(msrOn_);
    monitorActions->addWidget(recordButton_);
    auto *limits = new QHBoxLayout;
    limits->setSpacing(theme::GAP_S);
    limitReadings_ = {
        {QStringLiteral("PPT"), telemetryui::addReading(limits, QStringLiteral("PPT"), {}, nullptr, "power")},
        {QStringLiteral("TDC"), telemetryui::addReading(limits, QStringLiteral("TDC"), {}, nullptr, "pulse")},
        {QStringLiteral("EDC"), telemetryui::addReading(limits, QStringLiteral("EDC"), {}, nullptr, "limit")},
        {QStringLiteral("THM"), telemetryui::addReading(limits, tr("Thermal limit"), {}, nullptr, "temp")},
    };
    for (auto *reading : std::as_const(limitReadings_)) reading->setTextFormat(Qt::RichText);
    auto *telemetryCards = new QBoxLayout(QBoxLayout::TopToBottom);
    telemetryCards->setSpacing(theme::GAP_XS);
    telemetryCards->addLayout(readings, 1);
    telemetryCards->addLayout(limits, 1);
    auto *monitorRow = new QHBoxLayout;
    monitorRow->setSpacing(theme::GAP_S);
    monitorRow->addLayout(telemetryCards, 1);
    monitorActions->addStretch();
    monitorRow->addLayout(monitorActions);
    monitor->addLayout(monitorRow, 1);
    }
    monitorDetails_ = new QLabel;
    monitorDetails_->setTextFormat(Qt::RichText);
    monitorDetails_->setProperty("tone", "dim");
    monitorDetails_->setWordWrap(true);
    monitorDetails_->hide();
    if (experimental) {  // one line under the tiles: headroom, and what holds the clocks
        monitorDetails_->setAlignment(Qt::AlignCenter);
        readings_->layout()->addWidget(monitorDetails_);
    } else {
        monitor->addWidget(monitorDetails_);
        root->addWidget(monitorBox);
    }

    connect(msrOn_, &QCheckBox::toggled, this, &RyzenTab::refreshRecordButton);
    auto *bClear = new QPushButton(tr("Clear"));
    bClear->setToolTip(tr("Empty every per-core field and untick Disable (nothing is sent)"));
    auto *bCores = new QPushButton(tr("Apply Per-Core"));
    bCores->setObjectName("btnAccent");
    connect(bClear, &QPushButton::clicked, this, &RyzenTab::clearCores);
    connect(bCores, &QPushButton::clicked, this, [this] { applyPerCore(); });
    auto *previewCores = new QPushButton(tr("Preview"));
    previewCores->setToolTip(tr("Check the per-core settings without sending an SMU command."));
    connect(previewCores, &QPushButton::clicked, this, [this] { applyPerCore({}, true); });
    if (experimental) {
        delete hdr;
        // The middle of the page: one offset for every core, with the dial over its field.
        acBox->setTitle(tr("All cores"));
        acBox->setProperty("tint", "accent");
        acHint->setWordWrap(true);
        acHint->setAlignment(Qt::AlignCenter);
        coreNote_->setWordWrap(true);
        coreNote_->setAlignment(Qt::AlignCenter);
        bAll->setText(tr("Apply to all"));
        bAll->setToolTip(tr("Apply All-Core"));
        const auto pair = [](QPushButton *a, QPushButton *b) {
            auto *row = new QHBoxLayout;
            row->setSpacing(theme::GAP_S);
            for (QPushButton *button : {a, b}) { button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed); row->addWidget(button, 1); }
            return row;
        };
        centre_ = new QBoxLayout(QBoxLayout::TopToBottom, acBox);
        centre_->setSpacing(theme::GAP_M);
        auto *dial = new QVBoxLayout;
        dial->addWidget(new pageparts::FieldDial(coall_, CO_MIN, CO_MAX), 1);
        centre_->addLayout(dial, 1);
        auto *controls = new QVBoxLayout;
        controls->setSpacing(theme::GAP_M);
        controls->addWidget(acHint);
        controls->addLayout(pair(previewAll, bAll));
        controls->addStretch(1);
        controls->addWidget(coreNote_);
        controls->addWidget(modeBox, 0, Qt::AlignHCenter);
        controls->addStretch(1);
        controls->addLayout(pair(coSearch, liveCoRefresh_));
        centre_->addLayout(controls, 1);
        centreBox_ = acBox;
        auto *foot = new QHBoxLayout;
        foot->setContentsMargins(theme::GAP_S, 0, theme::GAP_S, theme::GAP_S);
        static_cast<QBoxLayout *>(curvePage_->layout())->addLayout(foot);
        trial_->fitBar();
        foot->addWidget(new pageparts::ActionBar(pageparts::strip({bReset, msrOn_, recordButton_}, theme::GAP_M),
                                                                 new pageparts::Keys(bClear, bCores, previewCores), trial_));
    } else {
        hdr->addWidget(bClear);
        hdr->addWidget(previewCores);
        hdr->addWidget(bCores);
        cl->addLayout(hdr);
    }
    applyButtons_ = {bReset, applySaved, bAll, bCores, previewAll, previewCores, bDel, bLoad, bClear};
    connect(profileCombo_, &QComboBox::currentIndexChanged, this, &RyzenTab::refreshWriteButtons);
    applySaved->setProperty("savedProfileAction", true);
    bDel->setProperty("savedProfileAction", true);
    for (auto *button : {bAll, bCores, coSearch, bDel, previewCores, bClear}) button->setProperty("requiresUnlock", true);
    for (auto *button : {bCores, previewCores, bClear}) button->setProperty("perCoreAction", true);
    perCoreApply_ = bCores;
    refreshLock_ = [this, acBox, modeBox = static_cast<QWidget *>(modeBox), bSave, coSearch, profileCombo = profileCombo_](bool unlocked) {
        const bool searching = privileged::coSearchActive();
        acBox->setEnabled(unlocked || searching);
        coall_->setEnabled(unlocked && !searching);
        // Not the whole box: a locked page must still scroll through the cores.
        modeBox->setEnabled(unlocked || searching);
        if (coreGrid_) coreGrid_->setEnabled(unlocked || searching);
        trial_->setEnabled(!searching);
        for (auto *field : std::as_const(fillEntries_)) field->setEnabled(!searching && ryzen::perCoreSupported());
        for (const auto &slot : std::as_const(slots_)) {
            slot.disable->setEnabled(!searching && ryzen::perCoreSupported());
            slot.entry->setEnabled(!searching && ryzen::perCoreSupported() && !slot.disable->isChecked());
        }
        msrOn_->setEnabled(unlocked);
        refreshRecordButton();
        bSave->setEnabled(unlocked && !searching && !advanced_->active());
        profileCombo->setEnabled(!searching);
        coSearch->setEnabled(searching || (!busy_ && unlocked));
        refreshWriteButtons();
    };
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, [this](bool unlocked) { refreshLock_(unlocked); });
    connect(&operations::events(), &operations::Events::changed, this,
            [this] { refreshLock_(unlock::Manager::instance().unlocked()); });
    refreshLock_(unlock::Manager::instance().unlocked());

    auto *cards = coreCards_ = new QGridLayout;
    cards->setSpacing(8);
    // The CCD cards (about 150 widgets with their own style sheets) are made when the Curve Optimizer page is
    // first shown, or when something reads or fills the slots first: ensureCores(). Until then the slots stay
    // findable in the setting search through bare anchors with the same ids.
    for (int ccd = 0; ccd < ccdCount_; ++ccd)
        for (int s = 0; s < SLOTS_PER_CCD; ++s) {
            auto *anchor = new QWidget;
            anchor->hide();
            navigationtargets::mark(anchor, QStringLiteral("ryzen.ccd.%1.slot.%2").arg(ccd).arg(s),
                tr("CCD %1 / SMU slot %2").arg(ccd).arg(s), slotHint(layout_, ccd, s) + QStringLiteral(" CO per-core çekirdek ofset"));
            cards->addWidget(anchor, 0, 0);
            slotAnchors_.append(anchor);
        }

    auto *gridHost = new QWidget;
    gridHost->setObjectName("ryzenGrid");
    gridHost->setStyleSheet("#ryzenGrid { background: transparent; }");
    gridHost->setLayout(cards);
    coreGrid_ = gridHost;
    if (experimental) {
        cards->setContentsMargins(0, 0, 0, 0);
        cards->setSpacing(theme::GAP_M);
        cl->addWidget(gridHost, 1);
        placeCores();
    } else {
        auto *scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(gridHost);
        coreScroll_ = scroll;
        fitCoreScroll();
        cl->addWidget(scroll, 1);
    }
    root->addWidget(coreBox, experimental ? 0 : 1);

    auto *logBox = experimental ? new QWidget : box(tr("Output / Log"), "box_grey");
    auto *ll = new QVBoxLayout(logBox);
    if (experimental) ll->setContentsMargins(0, 0, 0, 0);
    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setObjectName("terminal");
    log_->setMaximumBlockCount(2000);
    ll->addWidget(log_);
    if (experimental) {  // three lines at least; it takes what the rows leave
        log_->setMinimumHeight(log_->fontMetrics().lineSpacing() * 3 + theme::GAP_L);
        log_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
        log_->installEventFilter(this);
    } else log_->setMinimumHeight(54);
    if (experimental) root->addWidget(experimentalui::disclosure(tr("ACTIVITY LOG  ·  Diagnostics"), logBox, true));
    else log_->setMaximumHeight(90);
    root->addWidget(logBox, experimental ? 1 : 0);
    if (experimental) {
        root->addStretch(0);  // with the log closed the rest stays free
        logBox_ = logBox;
        curveControls_->installEventFilter(this);
        curveScroll->viewport()->installEventFilter(this);
    }

    monTimer_ = new QTimer(this);
    refreshrate::follow(monTimer_, refreshrate::Group::Processor, MONITOR_MS);
    connect(monTimer_, &QTimer::timeout, this, [this] { if (recording_ || !pause_->skip()) monitorTick(); });
    pause_ = new onscreen::PollPause(this, [this] {
        monTimer_->stop();
        if (smart::silentHelperAccess()) stopMsrStream();
    }, [this] {
        if (!monitorShown()) return;
        monitorTick();
        monTimer_->start();
        if (msrOn_->isChecked()) startMsrStream();
    });

    onscreen::whenShown(curveControls_, [this] { ensureCores(); });

    reloadProfiles();
    refreshLock_(unlock::Manager::instance().unlocked());
    for (int c = 0; c < ccdCount_; ++c) activeCcds_.insert(c);
    updateParked();

    log(tr("%1 CCD(s), %2 fixed SMU slots each (%3 total).").arg(ccdCount_).arg(SLOTS_PER_CCD).arg(ccdCount_ * SLOTS_PER_CCD));
    if (!layout_.ccdCount) log(tr("CCD topology could not be read from sysfs — assuming %1 CCDs. Verify before applying.").arg(CCD_FALLBACK), "err");
    if (!mismatch.isEmpty()) log(tr("Partially-populated CCD detected — see the notice above about SMU slot IDs vs. OS core IDs."), "cmd");
    bool cppc = false;
    for (const auto &l : std::as_const(layout_.cores)) for (const auto &c : l) cppc |= c.highestPerf.has_value();
    for (auto it = layout_.cores.cbegin(); it != layout_.cores.cend(); ++it) {
        QStringList c;
        for (const auto &pc : it.value()) c << QStringLiteral("%1").arg(pc.cpus.first());
        log(tr("%1 = CPUs (first thread per core): %2").arg(ccdName(it.key()), c.join(' ')), "info");
    }
    log(cppc ? tr("CPPC highest_perf read per core from sysfs — shown in the 'cppc' column.")
             : tr("CPPC highest_perf not available from sysfs on this system — cppc column shows '–'."), cppc ? "info" : "cmd");
    if (!profilesReady_) log(tr("Profile directory is not writable: %1").arg(ryzen::profilesDir()), "err");
}

namespace {
// A number with a bar beside it: its share of the highest one read so far.
class MeterLabel : public QLabel {
public:
    MeterLabel() : QLabel(QStringLiteral("–")) {}
    /// 0 to 1: how much larger the bar and the number are drawn.
    void setGrowth(double g) { if (g != growth_) { growth_ = g; update(); } }
    void setShare(double share) { if (share != share_) { share_ = share; update(); } }
    /// The bar grows from the middle of the page outwards; `inkOf` is the CCD's colour. `rail` off: the number alone.
    void setLook(bool mirrored, const char *const *inkOf, bool rail) { mirrored_ = mirrored; ink_ = inkOf; rail_ = rail; }
protected:
    void paintEvent(QPaintEvent *event) override {
        if (!theme::experimentalEnabled()) { QLabel::paintEvent(event); return; }
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor ink = dials::token(*ink_);
        if (!rail_) {  // a number over a hairline of its share
            p.setPen(dials::token(isEnabled() ? theme::FG : theme::MUTED));
            p.drawText(rect(), Qt::AlignCenter, text());
            const QRectF line(width() / 2.0 - 16, height() / 2.0 + fontMetrics().height() / 2.0 + 1, 32, 2);
            p.fillRect(line, dials::pit());
            const double lit = line.width() * std::clamp(share_, 0.0, 1.0);
            p.fillRect(QRectF(mirrored_ ? line.right() - lit : line.left(), line.top(), lit, line.height()), ink);
            return;
        }
        QFont f = font();
        if (!theme::displayFamily().isEmpty()) f.setFamily(theme::displayFamily());
        f.setWeight(QFont::DemiBold);
        f.setPointSizeF(f.pointSizeF() * (1.1 + 0.3 * growth_));
        p.setFont(f);
        const int number = QFontMetrics(f).horizontalAdvance(QStringLiteral("00000")) + 2;
        p.setPen(dials::token(isEnabled() ? theme::FG : theme::MUTED));
        p.drawText(QRect(mirrored_ ? 0 : width() - number, 0, number, height()), Qt::AlignCenter, text());
        const double tall = 14 + 8 * growth_, left = mirrored_ ? number + theme::GAP_S : 0;
        QRectF rail(left, height() / 2.0 - tall / 2, width() - number - theme::GAP_S, tall);
        if (rail.width() < 20) return;
        p.setPen(QPen(dials::alpha(dials::token(theme::FG), 0.07), 1));
        p.setBrush(dials::pit());
        p.drawRoundedRect(rail, tall / 2, tall / 2);
        if (share_ <= 0) return;
        const double wide = std::max(tall, rail.width() * std::min(1.0, share_));
        if (mirrored_) rail.setLeft(rail.right() - wide); else rail.setWidth(wide);
        rail.adjust(1, 1, -1, -1);
        QLinearGradient fill(mirrored_ ? rail.topRight() : rail.topLeft(), mirrored_ ? rail.topLeft() : rail.topRight());
        fill.setColorAt(0, dials::alpha(ink, 0.45));
        fill.setColorAt(1, ink);
        p.setPen(Qt::NoPen);
        p.setBrush(theme::richGraphics() ? QBrush(fill) : QBrush(ink));
        p.drawRoundedRect(rail, tall / 2 - 1, tall / 2 - 1);
    }
private:
    bool mirrored_ = false, rail_ = true;
    const char *const *ink_ = &theme::ACCENT;
    double share_ = 0, growth_ = 0;
};

void meter(QLabel *label, double value, double peak) {
    if (!theme::experimentalEnabled()) return;
    static_cast<MeterLabel *>(label)->setShare(peak > 0 ? value / peak : 0);
}
}

// Builds the CCD cards once (see the constructor): the slot rows replace their search anchors, then the cards
// take the lock, parking and CPPC state the rest of the page already shows.
void RyzenTab::ensureCores() {
    if (coresBuilt_) return;
    coresBuilt_ = true;
    for (QWidget *anchor : std::as_const(slotAnchors_)) {
        navigationtargets::forget(anchor);
        delete anchor;
    }
    slotAnchors_.clear();
    const char *const accents[] = {theme::OK, theme::ACCENT, theme::PURPLE, theme::INFO};
    const bool studio = theme::experimentalEnabled();
    const char *const *const inks[] = {&theme::INFO, &theme::PURPLE, &theme::OK, &theme::WARN};
    slots_.reserve(ccdCount_ * SLOTS_PER_CCD);
    for (int ccd = 0; ccd < ccdCount_; ++ccd) {
        const char *accent = accents[ccd % 4];
        const char *const *ink = inks[ccd % 4];
        // Experimental: the CCD at the left is the mirror image of the one at the right; offsets meet in the middle.
        const bool mirrored = studio && ccd % 2 == 0 && ccdCount_ > 1;
        const auto at = [mirrored](int column) { return mirrored ? COLS - 1 - column : column; };

        auto *card = new QFrame;
        card->setObjectName("ccdCard");
        // Keep the CCD's identity in its title, not a bright frame around
        // every row: instrumentation should be readable rather than decorative.
        if (studio) card->setProperty("tint", ccd % 2 ? "purple" : "cpu");  // look: theme.cpp
        else
            theme::setLiveSheet(card, [accent] { return QStringLiteral("#ccdCard { background: %1; border: 1px solid %2; border-top: 2px solid %3; border-radius: 6px; }")
                                    .arg(theme::BG2, theme::BORDER_SOFT, accent); });
        auto *g = new QGridLayout(card);
        if (studio) g->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
        else g->setContentsMargins(8, 6, 8, 6);
        g->setHorizontalSpacing(studio ? theme::GAP_S : 14);
        g->setVerticalSpacing(studio ? 4 : 1);

        // Row 0: title + quick fill
        auto *title = new QLabel(ccdName(ccd));
        ccdTitles_[ccd] = title;
        if (studio) { title->setProperty("role", "cardTitle"); title->setTextFormat(Qt::RichText); }
        else theme::setLiveSheet(title, [accent] { return QStringLiteral("color:%1; font-weight:700; font-size:11pt; background:transparent;").arg(accent); });
        auto *fillBar = studio ? nullptr : new QHBoxLayout;
        if (fillBar) fillBar->setSpacing(6);
        auto *fill = new QLineEdit;
        fill->setPlaceholderText(QStringLiteral("%1 … %2").arg(CO_MIN).arg(CO_MAX));
        fill->setFixedWidth(84);
        fill->setAlignment(Qt::AlignCenter);
        fill->setValidator(new QIntValidator(CO_MIN, CO_MAX, fill));
        fill->setToolTip(tr("Fill every enabled slot of CCD%1 with this offset").arg(ccd));
        auto *fb = new QPushButton(tr("Fill"));
        fb->setProperty("perCoreAction", true);
        applyButtons_.append(fb);
        connect(fill, &QLineEdit::returnPressed, this, [this, ccd] { fillCcd(ccd); });
        connect(fb, &QPushButton::clicked, this, [this, ccd] { fillCcd(ccd); });
        fillEntries_[ccd] = fill;
        if (!studio) {
            fillBar->addStretch();
            fillBar->addWidget(fill);
            fillBar->addWidget(fb);
        }
        auto *temp = new QLabel;
        temp->setProperty("role", "muted");
        temp->setToolTip(tr("k10temp / zenpower Tccd%1 (CCD die temperature)").arg(ccd + 1));
        ccdTemps_[ccd] = temp;
        auto *power = new QLabel;
        power->hide();
        power->setProperty("role", "muted");
        power->setToolTip(tr("Sum of the available core power readings for this CCD."));
        ccdPowers_[ccd] = power;
        auto *ccdReadings = studio ? nullptr : new QHBoxLayout;
        if (ccdReadings) ccdReadings->setSpacing(theme::GAP_S);
        if (studio) {
            // Three parts, the outer two equally wide, so the name stands in the middle of the card.
            auto *readings = pageparts::strip({temp, power}), *filling = pageparts::strip({fill, fb});
            auto *name = pageparts::strip({new dials::GlyphTile(QStringLiteral("chip"), 24, ink), title});
            const auto hold = [](QWidget *part, Qt::Alignment side) {
                auto *half = new QWidget;
                auto *row = new QHBoxLayout(half);
                row->setContentsMargins(0, 0, 0, 0);
                row->addWidget(part, 0, side | Qt::AlignVCenter);
                half->setMinimumWidth(140);
                return half;
            };
            auto *head = new QHBoxLayout;
            head->addWidget(hold(mirrored ? readings : filling, Qt::AlignLeft), 1);
            head->addWidget(name);
            head->addWidget(hold(mirrored ? filling : readings, Qt::AlignRight), 1);
            g->addLayout(head, 0, 0, 1, COLS);
        } else {
            g->addWidget(title, 0, 0, 1, 3, Qt::AlignLeft | Qt::AlignVCenter);
            ccdReadings->addStretch();
            ccdReadings->addWidget(temp);
            ccdReadings->addWidget(power);
            ccdReadings->addStretch();
            g->addLayout(ccdReadings, 0, 3, 1, 2);
            g->addLayout(fillBar, 0, 5, 1, 2);
        }

        // Row 1: column headers — same grid, so they line up with the cells.
        const QString heads[] = {tr("Slot"), tr("Offset"), tr("Disable"), QStringLiteral("CPPC"),
                                 QStringLiteral("MHz"), QStringLiteral("V"), QStringLiteral("W")};
        for (int c = 0; c < COLS; ++c) {
            auto *h = new QLabel(heads[c]);
            h->setProperty("role", "muted");
            h->setAlignment(Qt::AlignCenter);
            if (c == 3) h->setToolTip(tr("Firmware preferred-core rank of each core (CPPC highest_perf).\n"
                "On X3D chips the 3D V-Cache mode (Optimizations) changes these ranks; the column always shows\n"
                "the frequency-mode ranking (recorded in frequency mode, reused in cache mode)."));
            if (c == 4) h->setToolTip(tr("Effective clock (APERF/MPERF, /proc/cpuinfo), highest thread of the core."));
            if (c == 5) h->setToolTip(tr("Requested core voltage from the VID (needs 'VID + power')."));
            if (c == 6) h->setToolTip(tr("RAPL core energy per second (needs 'VID + power')."));
            g->addWidget(h, 1, at(c));
        }
        auto *line = new QFrame;
        line->setFrameShape(QFrame::HLine);
        theme::setLiveSheet(line, [] { return QStringLiteral("color:%1;").arg(theme::BORDER_SOFT); });
        g->addWidget(line, 2, 0, 1, COLS);
        if (studio) line->hide();

        for (int s = 0; s < SLOTS_PER_CCD; ++s) {
            const QString cpuHint = slotHint(layout_, ccd, s);
            const int r = 3 + s;

            auto *id = new QLabel(QStringLiteral("S%1").arg(s));
            if (studio) {
                id->setFixedSize(30, 30);
                id->setAlignment(Qt::AlignCenter);
                theme::setLiveSheet(id, [ink, id] {
                    const QColor c = dials::token(*ink);
                    const QString rgb = QStringLiteral("%1, %2, %3").arg(c.red()).arg(c.green()).arg(c.blue());
                    return QStringLiteral("color:%1; font-weight:600; border-radius:%3px; border:1px solid rgba(%2, 0.55); background:rgba(%2, 0.18);")
                        .arg(dials::light() ? dials::blend(c, Qt::black, 0.45).name() : c.name(), rgb).arg(id->width() / 2);
                });
            } else {
                theme::setLiveSheet(id, [accent] { return QStringLiteral("color:%1; font-weight:600; background:transparent;").arg(accent); });
            }
            id->setToolTip(tr("Fixed SMU slot %1 of CCD%2 (hardware addressing, not the OS core id)\n").arg(s).arg(ccd) + cpuHint);
            g->addWidget(id, r, at(0), Qt::AlignCenter);

            auto *e = studio ? new pageparts::StepField(CO_MIN, CO_MAX) : new QLineEdit;
            navigationtargets::mark(e, QStringLiteral("ryzen.ccd.%1.slot.%2").arg(ccd).arg(s),
                tr("CCD %1 / SMU slot %2").arg(ccd).arg(s), cpuHint + QStringLiteral(" CO per-core çekirdek ofset"));
            e->setPlaceholderText(QStringLiteral("–"));
            e->setMinimumWidth(std::max(72, e->fontMetrics().horizontalAdvance(QString::number(CO_MIN)) + 18));
            e->setMinimumHeight(std::max(studio ? 24 : 20, e->fontMetrics().height() + 6));
            if (studio) { e->setObjectName(QStringLiteral("stepField")); fieldWide_ = std::max(104, e->minimumWidth() + 36); e->setFixedWidth(fieldWide_); }
            else e->setStyleSheet("padding: 0 4px;");
            e->setAlignment(Qt::AlignCenter);
            e->setValidator(new QIntValidator(CO_MIN, CO_MAX, e));
            trackOffsetEdits(e);
            e->setToolTip(tr("Curve Optimizer offset for this slot (%1..%2)").arg(CO_MIN).arg(CO_MAX) + QLatin1Char('\n')
                          + tr("Empty: not sent; its offset returns to 0."));
            g->addWidget(e, r, at(1), Qt::AlignCenter);

            auto *d = new QCheckBox;
            d->setToolTip(tr("Disable this SMU slot.\nTick it if your CPU has no physical core here (e.g. a 6-core CCD uses "
                             "only 6 of the 8 SMU slots). Not sent; its offset returns to 0."));
            connect(d, &QCheckBox::toggled, e, [e](bool on) {
                e->setEnabled(!on && !privileged::coSearchActive() && ryzen::perCoreSupported());
                if (on) e->clear();
            });
            connect(d, &QCheckBox::toggled, this, [this] {
                ++coFieldRevision_;
                if (!fillingFields_) slotsEdited_ = true;
            });
            g->addWidget(d, r, at(2), Qt::AlignCenter);

            auto *cppc = new QLabel(QStringLiteral("–"));  // filled by refreshCppc()
            cppc->setMinimumWidth(52);
            cppc->setAlignment(Qt::AlignCenter);
            g->addWidget(cppc, r, at(3), Qt::AlignCenter);

            auto liveCell = [&](int col) {
                auto *l = new MeterLabel;
                l->setMinimumWidth(44);
                l->setAlignment(Qt::AlignCenter);
                theme::setLiveSheet(l, [] { return QStringLiteral("color:%1; background:transparent;").arg(theme::experimentalEnabled() ? theme::FG : theme::FG_DIM); });
                // Clock and power also draw their share of the highest reading, so uneven cores stand out.
                l->setLook(mirrored, ink, col == 4);
                g->addWidget(l, r, at(col), theme::experimentalEnabled() && col != 5 ? Qt::Alignment() : Qt::AlignCenter);
                return l;
            };
            MeterLabel *mhz = liveCell(4);
            mhz->setMinimumWidth(studio ? 120 : 44);
            QLabel *volt = nullptr;
            if (studio) {
                volt = new QLabel(QStringLiteral("–"));
                volt->setProperty("role", "sensorDetail");
                g->addWidget(volt, r, at(5), Qt::AlignCenter);
            } else {
                volt = liveCell(5);
            }
            MeterLabel *watt = liveCell(6);
            slots_.append({ccd, s, e, d, id, cppc, mhz, volt, watt});
        }
        // Spare width is shared evenly, so the columns spread across the
        // card instead of bunching up on the left.
        // Experimental: by what each column holds; the bars take the most.
        constexpr int wide[COLS] = {1, 2, 1, 1, 9, 1, 1};
        for (int c = 0; c < COLS; ++c) g->setColumnStretch(at(c), studio ? wide[c] : 1);
        if (studio) {
            for (int c : {3, 5, 6}) g->setColumnMinimumWidth(at(c), 52);
            for (int s = 0; s < SLOTS_PER_CCD; ++s) { g->setRowStretch(3 + s, 1); g->setRowMinimumHeight(3 + s, 34); }
        } else {
            g->setRowStretch(3 + SLOTS_PER_CCD, 1);
        }
        ccdColumns_[ccd] = card;
        coreCards_->addWidget(card, 0, ccd);
        if (!studio) coreCards_->setColumnStretch(ccd, 1);
    }
    coreShape_ = -1;
    slotsOpened_ = 0;
    placeCores();

    // Queued: the layout counts the new cards only once they are shown, which Qt does from its event loop.
    QMetaObject::invokeMethod(this, [this] {
        fitCoreScroll();
        placeCores();
    }, Qt::QueuedConnection);
    refreshLock_(unlock::Manager::instance().unlocked());
    updateParked();
}

void RyzenTab::log(const QString &msg, const QString &level) {
    const QHash<QString, QPair<QString, QString>> style{
        {"info", {theme::FG_DIM, "  "}}, {"ok", {theme::OK, "OK"}}, {"err", {theme::DANGER, "!!"}}, {"cmd", {theme::WARN, ">>"}}};
    const auto [color, prefix] = style.value(level, style.value("info"));
    log_->appendHtml(QStringLiteral("<span style=\"color:%1;\">[%2]</span> <span style=\"color:%3;\">%4 %5</span>")
        .arg(theme::MUTED, QTime::currentTime().toString("HH:mm:ss"), color, prefix,
             msg.toHtmlEscaped().replace('\n', "<br>")));
}

std::pair<RyzenTab::Parse, int> RyzenTab::parse(const Slot &s) const {
    if (s.disable->isChecked()) return {Parse::Disabled, 0};
    const QString t = s.entry->text().trimmed();
    if (t.isEmpty()) return {Parse::Empty, 0};
    bool ok = false;
    const int v = t.toInt(&ok);
    if (!ok) return {Parse::Invalid, 0};
    if (v < CO_MIN || v > CO_MAX) return {Parse::Range, v};
    return {Parse::Ok, v};
}

QList<RyzenTab::Slot *> RyzenTab::activeSlots() {
    ensureCores();
    QList<Slot *> out;
    for (Slot &s : slots_) if (activeCcds_.contains(s.ccd)) out << &s;
    return out;
}

void RyzenTab::setCoreMode(bool all) {
    ensureCores();
    activeCcds_.clear();
    for (int c = 0; c < (all ? ccdCount_ : 1); ++c) activeCcds_.insert(c);
    for (auto it = ccdColumns_.cbegin(); it != ccdColumns_.cend(); ++it) {
        const bool vis = activeCcds_.contains(it.key());
        it.value()->setVisible(vis);
    }
    placeCores();
    updateCoreNote();  // a hidden CCD keeps its fields; activeSlots() leaves them out of an apply and a profile
    log(all ? tr("Core mode: All CCDs (%1 slots)").arg(ccdCount_ * SLOTS_PER_CCD)
            : tr("Core mode: CCD0 Only (%1 slots)").arg(SLOTS_PER_CCD));
}

void RyzenTab::clearCores() {
    for (Slot *s : activeSlots()) { s->disable->setChecked(false); s->entry->clear(); }
    log(tr("Per-core fields cleared."));
}

void RyzenTab::fillCcd(int ccd) {
    ensureCores();
    const QString t = fillEntries_.value(ccd)->text().trimmed();
    bool ok = false;
    const int v = t.toInt(&ok);
    if (t.isEmpty()) { QMessageBox::warning(this, tr("Missing Value"), tr("Enter an offset to fill CCD%1 with.").arg(ccd)); return; }
    if (!ok || v < CO_MIN || v > CO_MAX) {
        QMessageBox::warning(this, tr("Out of Range"), tr("Offset must be within %1..%2.").arg(CO_MIN).arg(CO_MAX));
        return;
    }
    int n = 0;
    for (Slot &s : slots_) if (s.ccd == ccd && !s.disable->isChecked()) { s.entry->setText(QString::number(v)); ++n; }
    if (n) log(tr("CCD%1: filled %2 slot(s) with offset %3. Click 'Apply Per-Core' to send it.").arg(ccd).arg(n).arg(v));
    else log(tr("CCD%1: every slot is disabled, nothing filled.").arg(ccd), "err");
}

// ── apply ───────────────────────────────────────────────────────────────────

void RyzenTab::setBusy(bool b) {
    busy_ = b;
    refreshWriteButtons();
    operations::notifyChanged();
    if (!b && liveReadPending_) QTimer::singleShot(0, this, &RyzenTab::refreshLiveOffsets);
}

bool RyzenTab::trialActive() const { return advanced_->active() || trial_->running(); }

void RyzenTab::refreshWriteButtons() {
    const bool unlocked = unlock::Manager::instance().unlocked();
    for (QPushButton *p : std::as_const(applyButtons_))
        p->setEnabled(!busy_ && !privileged::coSearchActive() && (!advanced_->active() || p->property("coRecovery").toBool()) && (!p->property("requiresUnlock").toBool() || unlocked)
                      && (!p->property("savedProfileAction").toBool() || !profileCombo_->currentData().toString().isEmpty())
                      && (!p->property("perCoreAction").toBool() || ryzen::perCoreSupported())
                      && (p != perCoreApply_ || parkedNow_.isEmpty()));
}

// Why the per-core table cannot be applied, or what applying it also does.
void RyzenTab::updateCoreNote() {
    const QString text = !ryzen::perCoreSupported() ? tr("Per-core offsets are not supported on this processor; the table is for monitoring only.")
        : !parkedNow_.isEmpty() ? tr("Bring the parked CCD online first.")
        : !activeCcds_.isEmpty() && activeCcds_.size() < ccdCount_ ? tr("Applying sets the other CCDs to 0.") : QString();
    coreNote_->setText(text);
    coreNote_->setVisible(!text.isEmpty());
}

void RyzenTab::refreshRecordButton() {
    // Locking the page must not take away the way to stop a recording.
    recordButton_->setEnabled(recording_ || (msrOn_->isEnabled() && msrOn_->isChecked()));
}

// The active curve changed: read it again, but never over a loaded profile or unsaved edits.
void RyzenTab::curveChanged(bool fieldsMatch) {
    if (loadedName_.isEmpty() && !coallEdited_ && !slotsEdited_) requestLiveOffsets();
    else liveNote_->setVisible(!fieldsMatch);
}

bool RyzenTab::applyAllCore(std::function<void()> then, bool preview) {
    const QString t = coall_->text().trimmed();
    bool ok = false;
    const int v = t.toInt(&ok);
    if (t.isEmpty()) { QMessageBox::warning(this, tr("Missing Value"), tr("Please enter an all-core offset value.")); return false; }
    if (!ok || v < CO_MIN || v > CO_MAX) {
        QMessageBox::warning(this, tr("Out of Range"), tr("Offset must be within %1..%2.").arg(CO_MIN).arg(CO_MAX));
        return false;
    }
    QJsonObject params = namedProfile(QStringLiteral("set_coall"));
    params["value"] = v;
    return runOp("set_coall", params, std::move(then), preview);
}

void RyzenTab::applyReset() { runOp("reset", {}); }

void RyzenTab::offerTrial(const QString &id, qint64 deadline) {
    trial_->offerManaged(deadline, [this, id, deadline](TrialBar::Decision decision) {
        trialControl(decision == TrialBar::Decision::Keep ? QStringLiteral("trial_keep")
            : decision == TrialBar::Decision::Revert ? QStringLiteral("trial_revert") : QStringLiteral("trial_status"), id, deadline);
    });
}

void RyzenTab::trialControl(const QString &op, const QString &id, qint64 deadline) {
    if (privileged::coSearchActive()) {
        log(privileged::coSearchUnavailable(), "err");
        if (TrialBar::nowMs() < deadline) offerTrial(id, deadline);
        return;
    }
    privileged::runUntilExit(helperPath(), QJsonObject{{"op", op}, {"params", QJsonObject{{"trial", id}}}}, this,
        [this, id, deadline](const privileged::Result &r) {
            const bool restored = r.json.contains("rollback_verification");
            // Closed elsewhere (a reset from the tray or a scene): there is nothing left to keep or revert.
            const bool ended = r.json.value("trial_missing").toBool();
            if (ended) {
                trial_->showManagedResult(tr("This trial had already ended. Check the live values."), false);
            } else if (r.json.value("kept").toBool()) {
                trial_->showManagedResult(tr("Trial curve kept."), true);
                log(tr("Trial curve kept."), "ok");
            } else if (r.json.value("rollback_verification").toString() == QLatin1String("verified")) {
                trial_->showManagedResult(tr("Previous CO curve restored and verified."), true);
            } else {
                trial_->showManagedResult(tr("Trial outcome unavailable. See the curve log."), false);
            }
            if (!r.ok()) log(tr("Trial operation failed: %1").arg(r.message()), "err");
            reportRollback(r.json);
            if (restored || ended) curveChanged(false);
            // Refused (locked, another operation): the helper's trial still runs, so keep its buttons.
            else if (!r.ok() && TrialBar::nowMs() < deadline) offerTrial(id, deadline);
        }, PKEXEC_TIMEOUT_MS);
}

// Why `text` is not an offset the helper accepts; empty when it is one, or when the field is empty.
static QString fieldProblem(const QString &label, const QString &text) {
    const QString t = text.trimmed();
    if (t.isEmpty()) return {};
    bool ok = false;
    const int v = t.toInt(&ok);
    if (!ok) return RyzenTab::tr("%1: not a number ('%2')").arg(label, t);
    if (v < CO_MIN || v > CO_MAX) return RyzenTab::tr("%1: %2 is outside %3..%4").arg(label).arg(v).arg(CO_MIN).arg(CO_MAX);
    return {};
}

bool RyzenTab::applyPerCore(std::function<void()> then, bool preview) {
    QJsonArray entries;
    QStringList problems;
    int skipped = 0, parkedSkipped = 0;
    updateParked();
    if (!preview && !parkedNow_.isEmpty()) { log(tr("Bring the parked CCD online first."), "err"); return false; }
    for (Slot *s : activeSlots()) {
        if (parkedNow_.contains(s->ccd)) { parkedSkipped += parse(*s).first == Parse::Ok; continue; }
        const auto [st, v] = parse(*s);
        switch (st) {
        case Parse::Disabled: ++skipped; break;
        case Parse::Empty: break;
        case Parse::Invalid:
        case Parse::Range: problems << fieldProblem(QStringLiteral("CCD%1/S%2").arg(s->ccd).arg(s->slot), s->entry->text()); break;
        case Parse::Ok: entries.append(QJsonObject{{"ccd", s->ccd}, {"ccx", 0}, {"core", s->slot}, {"coper", v}}); break;
        }
    }
    if (!problems.isEmpty()) {
        QMessageBox::warning(this, tr("Invalid Values"), tr("Nothing was applied. Fix these first:\n\n%1").arg(problems.join('\n')));
        for (const QString &p : problems) log(p, "err");
        return false;
    }
    if (entries.isEmpty()) { QMessageBox::information(this, tr("No Input"), tr("No per-core values have been entered.")); return false; }
    if (parkedSkipped) log(tr("Skipping %1 slot(s) on the parked CCD (kept in the profile).").arg(parkedSkipped), "cmd");
    if (skipped) log(tr("%1 disabled slot(s) not sent; their offsets return to 0.").arg(skipped));
    QJsonObject params = namedProfile(QStringLiteral("set_coper_batch"));
    params["entries"] = entries;
    return runOp("set_coper_batch", params, std::move(then), preview);
}

bool RyzenTab::runOp(const QString &op, const QJsonObject &params, std::function<void()> then, bool preview) {
    if (privileged::coSearchActive()) { log(privileged::coSearchUnavailable(), "err"); return false; }
    if (busy_) { log(tr("Previous operation still running, please wait."), "err"); return false; }
    const bool applying = !preview && (op == QLatin1String("set_coall") || op == QLatin1String("set_coper_batch"));
    if (applying && trialActive()) {
        log(tr("Keep or revert the active trial before applying another curve."), "err");
        return false;
    }
    QJsonObject writeParams = params;
    if (applying) {
        int mostNegative = params.value("value").toInt();
        for (const auto &entry : params.value("entries").toArray())
            mostNegative = std::min(mostNegative, entry.toObject().value("coper").toInt());
        if (!ryzen::confirmExtreme(this, mostNegative)) return false;
        if (mostNegative < ryzen::ExtremeThreshold) writeParams["allow_extreme"] = true;
    }
    const bool timed = applying && trial_->wanted();
    if (timed) {
        updateParked();
        if (!parkedNow_.isEmpty()) { log(tr("Bring the parked CCD online first."), "err"); return false; }
    }
    if (!preview) ++coFieldRevision_;
    const quint64 revision = coFieldRevision_;
    // A hidden CCD goes to 0 but keeps its fields: shown again, they would not be the active curve.
    const bool hiddenDiffer = std::any_of(slots_.cbegin(), slots_.cend(), [this](const Slot &s) {
        return !activeCcds_.contains(s.ccd) && parse(s).second != 0;
    });
    log(tr("Sending '%1' via pkexec... (you may be prompted for a password)").arg(op), "cmd");
    setBusy(true);
    // A separate trial operation makes older helpers refuse it before any offset write.
    QJsonObject request{{"op", preview ? QStringLiteral("preview") : timed ? QStringLiteral("trial_apply") : op}, {"params", writeParams}};
    if (preview || timed) request["action"] = op;
    privileged::runUntilExit(helperPath(), request, this,
        [this, then, op, preview, timed, writeParams, revision, hiddenDiffer](const privileged::Result &r) {
            setBusy(false);
            if (preview) {
                if (!r.ok()) {
                    log(tr("Preview failed. %1").arg(r.message()), "err");
                    return;
                }
                const auto plan = r.json.value("plan").toObject();
                if (!r.json.value("dry_run").toBool() || plan.isEmpty()) {
                    log(tr("The helper did not return a preview."), "err");
                    return;
                }
                QStringList lines;
                if (plan.contains("all_core"))
                    lines << tr("All-core offset %1").arg(plan.value("all_core").toInt());
                if (plan.value("reset_first").toBool())
                    lines << tr("Reset all offsets to 0 before applying the per-core values.");
                for (const auto &entry : plan.value("entries").toArray()) {
                    const auto core = entry.toObject();
                    lines << tr("CCD%1/S%2: offset %3").arg(core.value("ccd").toInt())
                                .arg(core.value("core").toInt()).arg(core.value("coper").toInt());
                }
                if (r.json.value("requires_extreme_confirmation").toBool())
                    lines << tr("Offsets below %1 require explicit confirmation.").arg(r.json.value("extreme_threshold").toInt());
                log(tr("Preview for %1. No SMU commands sent.").arg(r.json.value("family").toString()), "cmd");
                QMessageBox::information(this, tr("Curve Optimizer preview"), lines.join(QLatin1Char('\n')));
                return;
            }
            if (!r.reached) { log(r.error, "err"); return; }
            const auto verification = ryzenverification::describe(r.json, r.ok());
            log(verification.summary, verification.tone);
            if (!verification.samples.isEmpty()) {
                log(tr("Post-write readback (before any rollback):"), "cmd");
                for (const auto &sample : verification.samples) log(sample, "cmd");
            } else if (op == QLatin1String("set_coall") || op == QLatin1String("reset")) {
                log(tr("Requested all-core offset: %1").arg(op == QLatin1String("reset") ? 0 : writeParams.value("value").toInt()), "cmd");
            } else if (op == QLatin1String("set_coper_batch")) {
                for (const auto &entry : writeParams.value("entries").toArray()) {
                    const auto core = entry.toObject();
                    log(tr("CCD%1/S%2: requested %3").arg(core.value("ccd").toInt())
                        .arg(core.value("core").toInt()).arg(core.value("coper").toInt()), "cmd");
                }
            }
            if (!r.ok()) log(tr("Operation failed: %1").arg(r.message().isEmpty() ? tr("see per-core results below") : r.message()), "err");
            if (r.ok() && op == QLatin1String("reset")) trial_->cancel();
            if (r.ok() && timed) {
                const QString id = r.json.value("trial").toString();
                const qint64 deadline = r.json.value("deadline_ms").toInteger();
                if (id.isEmpty() || deadline <= 0) {
                    log(tr("The helper did not return a trial ID and deadline."), "err");
                    return;
                }
                if (!trial_->wanted()) {
                    trialControl(QStringLiteral("trial_revert"), id, deadline);
                } else {
                    offerTrial(id, deadline);
                }
            }
            const QJsonArray results = r.json.value("results").toArray();
            for (const auto &v : results) {
                const QJsonObject o = v.toObject();
                log(tr("Command CCD%1/S%2 -> offset %3 (%4)").arg(o.value("ccd").toInt()).arg(o.value("core").toInt())
                        .arg(o.value("coper").toInt()).arg(o.value("message").toString()),
                    o.value("ok").toBool() ? "cmd" : "err");
            }
            if (results.isEmpty() && r.json.contains("message")) log(r.json.value("message").toString());
            reportRollback(r.json);
            if (r.ok()) {
                const bool perCore = op == QLatin1String("set_coper_batch");
                if (revision == coFieldRevision_) {  // the fields that were sent are no longer unsaved edits
                    if (!perCore) coallEdited_ = false;
                    if (perCore || op == QLatin1String("reset")) slotsEdited_ = false;
                }
                if (op == QLatin1String("reset")) profileCombo_->setCurrentIndex(-1);
                // Edited while the helper ran: the fields show values that were not sent.
                curveChanged(revision == coFieldRevision_ && (perCore ? !hiddenDiffer : writeParams.contains("profile")));
            } else if (r.json.value("state").toString() == QLatin1String("unknown")) {
                curveChanged(false);  // the fields no longer say what the CPU runs with
            }
            if (r.ok() && then) then();
        }, PKEXEC_TIMEOUT_MS);
    return true;
}

void RyzenTab::reportRollback(const QJsonObject &result) {
    for (const auto &entry : result.value("rollback").toArray()) {
        const auto step = entry.toObject();
        const QString target = step.contains("coall") ? tr("All cores")
            : tr("CCD%1/S%2").arg(step.value("ccd").toInt()).arg(step.value("core").toInt());
        log(tr("Rollback · %1 · %2").arg(target, step.value("message").toString()),
            step.value("ok").toBool() ? "cmd" : "err");
    }
    const QString verification = result.value("rollback_verification").toString();
    const QString detail = result.value("rollback_detail").toString();
    if (verification == QLatin1String("verified")) log(tr("Previous CO curve restored and verified."), "ok");
    else if (verification == QLatin1String("mismatch")) log(tr("Restored CO values did not match: %1").arg(detail), "err");
    else if (verification == QLatin1String("conflict")) log(tr("The previous CO curve was not fully restored: %1").arg(detail), "err");
    else if (verification == QLatin1String("unavailable")) log(tr("Rollback readback unavailable: %1").arg(detail), "err");
    const QString note = result.value("note").toString();
    if (!note.isEmpty()) log(note, "cmd");
    if (result.value("state").toString() == QLatin1String("unknown"))
        log(tr("The current Curve Optimizer state is unknown."), "err");
}

// ── profiles ────────────────────────────────────────────────────────────────

QStringList RyzenTab::savedProfileNames() const {
    QStringList n = QDir(ryzen::profilesDir()).entryList({"*.json"}, QDir::Files, QDir::Name);
    for (QString &s : n) s.chop(5);
    return n;
}

void RyzenTab::reloadProfiles() {
    const QString prev = profileCombo_->currentData().toString();
    profileCombo_->clear();
    for (const QString &name : savedProfileNames()) profileCombo_->addItem(presetstorage::label(name), name);
    profileCombo_->setCurrentIndex(profileCombo_->findData(prev));  // none stays none
    updateVerified();  // a profile saved again under the same name changed its content
}

void RyzenTab::showActiveProfile(const QMap<QPair<int, int>, int> &live) {
    using ryzenprofilediff::Match;
    const auto read = [](const QString &name) { return profilediff::read(ryzen::profilesDir() + '/' + name + ".json").value_or(QJsonObject()); };
    // A profile without offsets says nothing the read could contradict.
    if (const QString name = profileCombo_->currentData().toString(); !name.isEmpty() && ryzenprofilediff::compare(read(name), live) != Match::No) return;
    int found = -1;
    for (int i = 0; found < 0 && i < profileCombo_->count(); ++i) {
        const auto profile = read(profileCombo_->itemData(i).toString());
        // The read says nothing about advanced settings, so such a profile is not claimed to be active.
        if (!profile.contains("advanced") && ryzenprofilediff::compare(profile, live) == Match::Yes) found = i;
    }
    profileCombo_->setCurrentIndex(found);
}

// The badge next to the profile: the newest CPU test (Health → Curve stability) run while this profile, as it is
// saved now, was applied. Saving the profile again changes its content, so an old result no longer shows.
void RyzenTab::updateVerified() {
    const QString name = profileCombo_->currentData().toString();
    QFile f(ryzen::profilesDir() + QLatin1Char('/') + name + QStringLiteral(".json"));
    const QJsonObject r = !name.isEmpty() && f.open(QIODevice::ReadOnly) && f.size() < 256 * 1024
        ? cpustress::verification(cpustress::load(), name, cpustress::profileHash(f.readAll())) : QJsonObject();
    verified_->setVisible(!r.isEmpty());
    if (r.isEmpty()) return;
    const QString v = r.value(QStringLiteral("verdict")).toString();
    const bool pass = v == QLatin1String("pass");
    const bool ram = cpustress::ramSuspect(r);
    verified_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(pass ? theme::OK : ram ? theme::WARN : theme::DANGER,
        pass ? tr("✓ verified") : ram ? tr("⚠ RAM or core") : v == QLatin1String("crashed") ? tr("✗ crashed") : tr("✗ failed")));
    const QString test = r.value(QStringLiteral("mode")).toString() == QLatin1String("percore") ? tr("per-core") : tr("all-core");
    QString tip = tr("CPU test (Health → Curve stability), %1 %2, %3: %4")
        .arg(test, CpuStressBox::loadName(r.value(QStringLiteral("load")).toString()),
             QDateTime::fromSecsSinceEpoch(r.value(QStringLiteral("t")).toInteger()).toString(QStringLiteral("yyyy-MM-dd HH:mm")),
             pass ? tr("passed") : v == QLatin1String("crashed") ? tr("the machine went down") : tr("failed"));
    if (ram) tip += QLatin1Char('\n') + tr("This load also uses the RAM: run the memory test before you blame the core.");
    verified_->setToolTip(tip);
}

QJsonObject RyzenTab::currentState() {
    QJsonArray cores;
    for (Slot *s : activeSlots()) {
        const auto [st, v] = parse(*s);
        cores.append(QJsonObject{{"ccd", s->ccd}, {"ccx", 0}, {"slot", s->slot},
                                 {"coper", st == Parse::Ok ? QJsonValue(v) : QJsonValue()},
                                 {"disabled", s->disable->isChecked()}});
    }
    bool ok = false;
    const int coall = coall_->text().trimmed().toInt(&ok);
    return {{"version", "2.0.0"}, {"ccd_count", ccdCount_}, {"coall", ok ? QJsonValue(coall) : QJsonValue()}, {"cores", cores}};
}

void RyzenTab::saveProfile() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    if (!profilesReady_) { QMessageBox::critical(this, tr("Save Error"), tr("Profile directory is not writable:\n%1").arg(ryzen::profilesDir())); return; }
    // Scenes, the tray and game mode ignore the all-core value when the profile has per-core offsets.
    bool saveAllCore = true, savePerCore = true;
    if (advanced_->includeOffsets()) {
        QStringList problems{fieldProblem(tr("All-core"), coall_->text())};
        bool differs = false, filled = false;
        const QString all = coall_->text().trimmed();
        for (Slot *s : activeSlots()) {
            if (s->disable->isChecked()) continue;
            problems << fieldProblem(QStringLiteral("CCD%1/S%2").arg(s->ccd).arg(s->slot), s->entry->text());
            const auto [st, v] = parse(*s);
            filled |= st == Parse::Ok;
            differs |= !all.isEmpty() && st == Parse::Ok && v != all.toInt();
        }
        // A per-core profile puts every core it leaves out or disables back to 0, the all-core offset does not.
        for (Slot &s : slots_)
            differs |= filled && all.toInt() != 0 && !parkedNow_.contains(s.ccd)
                && (layout_.smuSlots.isEmpty() || layout_.smuSlots.value(s.ccd).contains(s.slot))
                && (!activeCcds_.contains(s.ccd) || parse(s).first != Parse::Ok);
        problems.removeAll(QString());
        if (!problems.isEmpty()) {
            QMessageBox::warning(this, tr("Invalid Values"), tr("Nothing was saved. Fix these first:\n\n%1").arg(problems.join('\n')));
            return;
        }
        if (!filled && all.isEmpty() && advanced_->targets().isEmpty()) {
            QMessageBox::information(this, tr("No Input"), tr("Nothing to save. Enter an offset or select an advanced target first."));
            return;
        }
        if (differs) {
            QMessageBox ask(QMessageBox::Question, tr("Save Profile"),
                tr("The all-core offset (%1) differs from the per-core offsets. A profile applies only one of them. Which one should it save?").arg(all),
                QMessageBox::Cancel, this);
            auto *allCore = ask.addButton(tr("All-core"), QMessageBox::AcceptRole);
            auto *perCore = ask.addButton(tr("Per-core"), QMessageBox::AcceptRole);
            ask.exec();
            if (ask.clickedButton() != allCore && ask.clickedButton() != perCore) return;
            saveAllCore = ask.clickedButton() == allCore;
            savePerCore = !saveAllCore;
        }
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save Profile"), tr("Profile name:"), QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok) return;
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9 _-]{0,63}\\z"));
    if (!re.match(name).hasMatch()) {
        QMessageBox::warning(this, tr("Invalid Name"), tr("Use 1-64 characters: letters, digits, space, underscore or hyphen, starting with a letter or digit."));
        return;
    }
    const QString path = ryzen::profilesDir() + '/' + name + ".json";
    if (QFile::exists(path) && QMessageBox::question(this, tr("Overwrite Profile"), tr("Profile '%1' already exists. Overwrite?").arg(name),
                                                     QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    QJsonObject state = currentState();
    if (!saveAllCore) state["coall"] = QJsonValue();
    if (!savePerCore) state["cores"] = QJsonArray();
    const QString op = profileOp(state);
    if (!advanced_->targets().isEmpty()) {
        state["advanced"] = advanced_->targets();
        if (!advanced_->includeOffsets()) {
            state["coall"] = QJsonValue();
            state["cores"] = QJsonArray();
        }
    }
    if (QFile old(path); advanced_->includeOffsets() && op != QLatin1String("set_coall") && old.open(QIODevice::ReadOnly) && old.size() <= 256 * 1024) {
        // A parked CCD is not in the grid: overwriting must not drop its offsets.
        QJsonArray cores = state.value("cores").toArray();
        for (const auto &v : QJsonDocument::fromJson(old.readAll()).object().value("cores").toArray())
            if (v.toObject().value("ccd").toInt() >= ccdCount_) cores.append(v);
        state["cores"] = cores;
    }
    QSaveFile f(path);
    const auto payload = QJsonDocument(state).toJson();
    if (!f.open(QIODevice::WriteOnly) || f.write(payload) != payload.size() || !f.commit()) {
        QMessageBox::critical(this, tr("Save Error"), f.errorString());
        return;
    }
    reloadProfiles();
    if (const int index = profileCombo_->findData(name); index >= 0) profileCombo_->setCurrentIndex(index);
    loadedName_ = advanced_->includeOffsets() ? name : QString();
    loadedState_ = currentState();
    loadedOp_ = op;
    log(tr("Profile saved: %1").arg(path));
}

// The write a profile stands for, as Scenes and centurion-gamemode choose it.
QString RyzenTab::profileOp(const QJsonObject &state) {
    for (const auto &core : state.value("cores").toArray())
        if (!core.toObject().value("disabled").toBool() && core.toObject().value("coper").isDouble()) return QStringLiteral("set_coper_batch");
    return QStringLiteral("set_coall");
}

// The saved profile the grid still shows unchanged (loaded or just saved), named in the apply request so the
// curve journal records "profile:NAME" (Health → Curve stability, the CPU test's verified badge); {} after an edit
// or when `op` is not what applying the profile would send.
QJsonObject RyzenTab::namedProfile(const QString &op) {
    if (loadedName_.isEmpty() || op != loadedOp_ || currentState() != loadedState_) return {};
    return {{"profile", loadedName_}};
}

bool RyzenTab::loadProfile() {
    const QString name = profileCombo_->currentData().toString();
    if (name.isEmpty()) { QMessageBox::information(this, tr("No Profile"), tr("No profile selected to load.")); return false; }
    QFile f(ryzen::profilesDir() + '/' + name + ".json");
    if (!f.open(QIODevice::ReadOnly)) { QMessageBox::critical(this, tr("Load Error"), f.errorString()); return false; }
    if (f.size() > 256 * 1024) { QMessageBox::critical(this, tr("Load Error"), tr("The profile file is larger than 256 KiB.")); return false; }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!doc.isObject()) { QMessageBox::critical(this, tr("Load Error"), pe.error ? pe.errorString() : tr("Profile file is not a JSON object.")); return false; }
    const QJsonObject d = doc.object();
    if (d.contains("advanced") && (d.value("advanced").toObject().isEmpty()
        || !RyzenAdvanced::knownTargets(d.value("advanced").toObject()))) {
        QMessageBox::critical(this,tr("Load Error"),tr("Invalid advanced settings."));
        return false;
    }
    ensureCores();
    liveReadPending_ = false;
    advanced_->load(d.value("advanced").toObject(),d.value("coall").isDouble() || !d.value("cores").toArray().isEmpty());
    ++coFieldRevision_;
    liveCoFields_.clear();
    coall_->setPlaceholderText((theme::experimentalEnabled() ? QStringLiteral("%1…%2") : QStringLiteral("%1 … %2")).arg(CO_MIN).arg(CO_MAX));
    const QJsonValue coall = d.value("coall");
    coall_->setText(coall.isDouble() ? QString::number(coall.toInt()) : QString());
    for (Slot &s : slots_) { s.disable->setChecked(false); s.entry->clear(); }
    int missing = 0;
    for (const auto &v : d.value("cores").toArray()) {
        const QJsonObject c = v.toObject();
        const int ccd = c.value("ccd").toInt(), ccx = c.value("ccx").toInt(),
                  slot = c.contains("slot") ? c.value("slot").toInt() : c.value("core").toInt();
        Slot *hit = nullptr;
        for (Slot &s : slots_) if (ccx == 0 && s.ccd == ccd && s.slot == slot) hit = &s;
        if (!hit) { ++missing; continue; }
        const bool dis = c.value("disabled").toBool();
        hit->disable->setChecked(dis);
        if (!dis && c.value("coper").isDouble()) hit->entry->setText(QString::number(c.value("coper").toInt()));
    }
    bool hidden = false;
    for (const Slot &s : slots_) hidden |= !activeCcds_.contains(s.ccd) && (s.disable->isChecked() || !s.entry->text().isEmpty());
    if (hidden) rAll_->setChecked(true);  // same set Scenes / centurion-gamemode apply
    // Advanced settings alone say nothing about the offsets: the fields go on showing the CPU's own.
    const bool offsets = coall.isDouble() || !d.value("cores").toArray().isEmpty();
    loadedName_ = offsets ? name : QString();
    loadedState_ = offsets ? currentState() : QJsonObject();
    loadedOp_ = profileOp(loadedState_);
    coallEdited_ = slotsEdited_ = false;
    liveNote_->hide();
    if (!offsets) requestLiveOffsets();
    log(tr("Profile loaded: %1").arg(name));
    if (missing) log(tr("%1 slot(s) in the profile do not exist on this topology (%2 CCD(s)) and were ignored.")
                         .arg(missing).arg(ccdCount_), "err");
    return true;
}

void RyzenTab::deleteProfile() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session) return;
    const QString name = profileCombo_->currentData().toString();
    if (name.isEmpty() || QMessageBox::question(this, tr("Delete Profile"), tr("Delete profile '%1'?").arg(name),
                                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    if (!QFile::remove(ryzen::profilesDir() + '/' + name + ".json")) { QMessageBox::critical(this, tr("Delete Error"), tr("Could not delete the profile.")); return; }
    if (name == loadedName_) {
        loadedName_.clear();
        loadedState_ = {};
    }
    reloadProfiles();
    log(tr("Profile deleted: %1").arg(name));
}

bool RyzenTab::applyNamedProfile(const QString &name) {
    if (privileged::coSearchActive()) { log(privileged::coSearchUnavailable(), "err"); return false; }
    if (busy_ || trialActive()) { log(tr("Previous operation still running, please wait."), "err"); return false; }
    int i = profileCombo_->findData(name);
    if (i < 0) { reloadProfiles(); i = profileCombo_->findData(name); }  // saved since the list was read
    if (i < 0) { QMessageBox::warning(this, tr("No Profile"), tr("Profile '%1' no longer exists.").arg(name)); return false; }
    profileCombo_->setCurrentIndex(i);
    if (!loadProfile()) return false;

    auto *main = qobject_cast<MainWindow *>(window());
    if (!main || !main->scenes() || trialActive()) return false;
    setBusy(true);
    const QPointer<RyzenTab> self(this);
    main->scenes()->applyCpuProfile(name, false, [self, revision = coFieldRevision_](bool ok, const QString &message) {
        if (!self) return;
        self->setBusy(false);
        self->advanced_->profileApplied(message);
        self->log(message, ok ? "ok" : "err");
        self->curveChanged(ok && revision == self->coFieldRevision_);
        if (!ok) QMessageBox::warning(self, tr("Apply profile"), message);
    });
    return true;
}

// ── parked CCD (Optimizations → Park a CCD) ─────────────────────────────────

void RyzenTab::fitCoreScroll() {
    if (!coreScroll_ || !coreGrid_) return;
    // A tab that has not been shown yet keeps the sizes its layouts and layout items cached
    // before the style changed (they are only refreshed when a layout is activated); drop
    // them so the measurement is made in the current style.
    for (QWidget *w : coreGrid_->findChildren<QWidget *>()) w->updateGeometry();
    for (QLayout *l : coreGrid_->findChildren<QLayout *>()) l->invalidate();
    coreScroll_->setMinimumHeight(std::min(coreGrid_->sizeHint().height(), 200));
}

void RyzenTab::placeCores() {
    if (!centreBox_) return;
    constexpr int MIDDLE = 270;
    QList<QWidget *> cards;
    for (QWidget *card : std::as_const(ccdColumns_)) if (!card->isHidden()) cards << card;
    int widest = 0;
    for (QWidget *card : std::as_const(cards)) widest = std::max(widest, card->layout()->minimumSize().width());
    const int room = width() - 40, gap = coreCards_->spacing(), all = int(cards.size()) * (widest + gap);
    const int shape = 10 * int(cards.size()) + (room >= all + MIDDLE ? 0 : room >= all - gap ? 1 : 2);
    if (shape == coreShape_) return;
    coreShape_ = shape;
    for (int c = 0; c < std::max(3, coreCards_->columnCount()); ++c) { coreCards_->setColumnStretch(c, 0); coreCards_->setColumnMinimumWidth(c, 0); }
    coreCards_->removeWidget(centreBox_);
    for (QWidget *card : std::as_const(ccdColumns_)) coreCards_->removeWidget(card);
    const int columns = std::max(1, int(cards.size()));
    const bool beside = shape % 10 == 0, across = shape % 10 == 1;
    centreBox_->setMaximumHeight(beside || room < 520 ? QWIDGETSIZE_MAX : 216);
    centre_->setDirection(beside || room < 520 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
    if (beside) {
        // Half of the CCDs on each side of the middle.
        const int left = std::max(1, columns / 2);
        for (int i = 0; i < cards.size(); ++i) {
            const int column = i < left ? i : i + 1;
            coreCards_->addWidget(cards[i], 0, column);
            coreCards_->setColumnStretch(column, 1);
        }
        coreCards_->addWidget(centreBox_, 0, left);
        coreCards_->setColumnMinimumWidth(left, MIDDLE);
    } else {
        coreCards_->addWidget(centreBox_, 0, 0, 1, across ? columns : 1);
        for (int i = 0; i < cards.size(); ++i) {
            coreCards_->addWidget(cards[i], across ? 1 : 1 + i, across ? i : 0);
            coreCards_->setColumnStretch(across ? i : 0, 1);
        }
    }
    queueFit();
}

bool RyzenTab::eventFilter(QObject *o, QEvent *e) {
    if (o == log_) {
        if (e->type() == QEvent::Resize) {  // asked before the log takes its new size: its end stays in sight
            QScrollBar *bar = log_->verticalScrollBar();
            if (bar->value() == bar->maximum()) QMetaObject::invokeMethod(bar, [bar] { bar->setValue(bar->maximum()); }, Qt::QueuedConnection);
        }
    } else if (e->type() == QEvent::Resize || e->type() == QEvent::LayoutRequest) {
        fitCurvePage();  // now: a frame drawn with the old rows in the new height flickers
    }
    return QWidget::eventFilter(o, e);
}

void RyzenTab::queueFit() {
    if (!logBox_ || fitQueued_) return;
    fitQueued_ = true;
    QMetaObject::invokeMethod(this, [this] { fitQueued_ = false; fitCurvePage(); }, Qt::QueuedConnection);
}

void RyzenTab::fitCurvePage() {
    if (fitting_ || !logBox_ || !centreBox_ || slots_.isEmpty()) return;
    const QScopedValueRollback<bool> fitting(fitting_, true);
    QLayout *page = curveControls_->layout();
    page->activate();
    const int shape = coreShape_ % 10, gap = coreCards_->spacing();
    int shown = 0, tallest = 0, sum = 0;
    for (QWidget *card : std::as_const(ccdColumns_)) {
        if (card->isHidden()) continue;
        const int least = card->minimumSizeHint().height() - slotsOpened_;
        ++shown;
        tallest = std::max(tallest, least);
        sum += least + gap;
    }
    if (!shown) return;
    // What the page takes with the rows at their closest, whatever they are now. Beside the CCDs a middle card that
    // is a little taller leaves their rows its height.
    const int centre = centreBox_->minimumSizeHint().height();
    const int cards = shape == 0 ? tallest : shape == 1 ? centre + gap + tallest : centre + sum;
    const int rows = shape == 2 ? shown * SLOTS_PER_CCD : SLOTS_PER_CCD;
    const int need = page->totalMinimumSize().height() - coreCards_->totalMinimumSize().height() + cards;
    const int trim = 3 * log_->fontMetrics().lineSpacing();
    const int opened = curvefit::opened({curveControls_->parentWidget()->height(), need, rows, !logBox_->isHidden(), trim}) * SLOTS_PER_CCD / rows;
    if (opened == slotsOpened_) return;
    slotsOpened_ = opened;
    const double grow = curvefit::growth(opened, SLOTS_PER_CCD);
    const bool grown = grow >= 0.5;
    for (QWidget *card : std::as_const(ccdColumns_))
        for (int s = 0; s < SLOTS_PER_CCD; ++s) static_cast<QGridLayout *>(card->layout())->setRowMinimumHeight(3 + s, curvefit::BASE - 4 + curvefit::part(opened, SLOTS_PER_CCD, s));
    const int circle = 30 + int(12 * grow) / 2 * 2;
    for (const Slot &s : std::as_const(slots_)) {
        for (QWidget *w : std::initializer_list<QWidget *>{s.entry, s.volt}) {
            if (w->property("grown").toBool() == grown) continue;
            w->setProperty("grown", grown);
            w->style()->unpolish(w);
            w->style()->polish(w);
        }
        if (s.row->width() != circle) {
            s.row->setFixedSize(circle, circle);
            theme::refreshLiveSheet(s.row);
        }
        s.entry->setFixedSize(fieldWide_ + int(20 * grow), std::max(27 + int(10 * grow), s.entry->fontMetrics().height() + 8));
        static_cast<MeterLabel *>(s.mhz)->setGrowth(grow);
        static_cast<MeterLabel *>(s.watt)->setGrowth(grow);
    }
}

void RyzenTab::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    placeCores();
}

// The height above is measured in the theme's metrics; at start-up the style sheet is applied
// after the window is built (theme.h), so measure again when it arrives. Queued: the children
// get their own StyleChange in no particular order, and only then are the layouts' cached sizes gone.
void RyzenTab::changeEvent(QEvent *e) {
    QWidget::changeEvent(e);
    if (e->type() == QEvent::StyleChange) {
        QMetaObject::invokeMethod(this, [this] {
            fitCoreScroll();
            placeCores();
            queueFit();
        }, Qt::QueuedConnection);
    }
}

void RyzenTab::refreshAdvanced() { advanced_->contextChanged(); }

void RyzenTab::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    updateCurveMonitor();
}

bool RyzenTab::monitorShown() const { return (readings_ ? readings_ : curveControls_)->isVisible(); }

void RyzenTab::updateCurveMonitor() {
    if (!monitorShown()) {
        monTimer_->stop();
        stopMsrStream();
        return;
    }
    if (!curveControls_->isVisible()) {  // another page under the same readings
        monitorTick();
        monTimer_->start();
        if (msrOn_->isChecked()) startMsrStream();
        return;
    }
    updateVerified();
    updateParked();
    // Selecting the CPU page after loading a mixed profile must not replace its offsets.
    if (loadedName_.isEmpty() && !liveOffsetsCurrent()) {
        if (coallEdited_ || slotsEdited_)
            liveCoRefresh_->setToolTip(tr("The active offsets may have changed. Your edits are kept; click to read the active offsets."));
        curveChanged(false);
    }
    monitorTick();
    monTimer_->start();
    if (msrOn_->isChecked()) startMsrStream();
}

void RyzenTab::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    monTimer_->stop();
    stopMsrStream();  // no root sampling while the tab (or window) is hidden
}

void RyzenTab::trackOffsetEdits(QLineEdit *entry) {
    connect(entry, &QLineEdit::textChanged, this, [this, entry] {
        liveCoFields_.remove(entry);
        ++coFieldRevision_;
        if (!fillingFields_) (entry == coall_ ? coallEdited_ : slotsEdited_) = true;
    });
}

void RyzenTab::requestLiveOffsets() {
    liveReadPending_ = true;
    QTimer::singleShot(0, this, &RyzenTab::refreshLiveOffsets);
}

static QString coStateToken() {
    const QFileInfo state(QStringLiteral("/run/centurion/co-state.json"));
    return state.exists() ? QStringLiteral("%1:%2").arg(state.lastModified().toMSecsSinceEpoch()).arg(state.size())
                          : QStringLiteral("none");
}

// Every CO write rewrites co-state.json, and a resume can reset the SMU: either one needs a new read.
// The Refresh button always reads.
bool RyzenTab::liveOffsetsCurrent() const {
    const qint64 suspend = sysinfo::suspendOffsetNs();
    return !liveReadToken_.isEmpty() && liveReadToken_ == coStateToken()
        && suspend >= 0 && liveReadSuspend_ >= 0 && qAbs(suspend - liveReadSuspend_) < 1'000'000'000;
}

void RyzenTab::refreshLiveOffsets() {
    ensureCores();
    if (!liveReadPending_ || liveReadInFlight_ || busy_ || !curveControls_->isVisible()) return;
    liveReadPending_ = false;
    // Expire values from the previous read while preserving any manual edits.
    fillingFields_ = true;
    for (QLineEdit *field : std::exchange(liveCoFields_, {})) field->clear();
    fillingFields_ = false;
    coall_->setPlaceholderText((theme::experimentalEnabled() ? QStringLiteral("%1…%2") : QStringLiteral("%1 … %2")).arg(CO_MIN).arg(CO_MAX));
    const auto unavailable = [this](const QString &reason) {
        const QString message = tr("Live CO readback unavailable: %1").arg(reason);
        liveCoRefresh_->setToolTip(message);
        log(message, "err");
    };
    if (!QFileInfo::exists(SMU_DRIVER)) {
        unavailable(tr("Load a supported ryzen_smu driver to read active offsets."));
        return;
    }

    liveReadInFlight_ = true;
    liveCoRefresh_->setToolTip(tr("Reading active offsets…"));
    const quint64 revision = coFieldRevision_;
    const QString picked = profileCombo_->currentData().toString();
    liveReadToken_.clear();
    const QString token = coStateToken();
    const qint64 suspend = sysinfo::suspendOffsetNs();
    privileged::runUntilExit(helperPath(), QJsonObject{{"op", "read_curve"}}, this,
        [this, unavailable, revision, picked, token, suspend](const privileged::Result &r) {
            liveReadInFlight_ = false;
            if (liveReadPending_) { refreshLiveOffsets(); return; }
            if (!isVisible()) return;
            if (!r.ok() || !r.json.value("live_readback").toBool()) {
                unavailable(r.message().isEmpty() ? tr("The helper did not return live offsets.") : r.message());
                return;
            }
            if (revision != coFieldRevision_) {
                liveCoRefresh_->setToolTip(tr("The fields were edited during the read. Refresh to load the active offsets."));
                return;
            }

            const auto offsets = r.json.value("offsets").toObject();
            QMap<QPair<int, int>, int> perCore;
            for (const auto &value : offsets.value("cores").toArray()) {
                const auto core = value.toObject();
                const auto key = qMakePair(core.value("ccd").toInt(-1), core.value("slot").toInt(-1));
                const int margin = core.value("coper").toInt(51);
                if (key.first < 0 || key.first >= ccdCount_ || key.second < 0 || key.second >= SLOTS_PER_CCD
                    || margin < -50 || margin > 50 || perCore.contains(key)) {
                    unavailable(tr("The helper returned an invalid SMU slot or offset."));
                    return;
                }
                perCore.insert(key, margin);
            }
            if (perCore.isEmpty()) {
                unavailable(tr("The helper did not return any SMU slots."));
                return;
            }

            const auto setValue = [this](QLineEdit *field, const QString &value) {
                field->setText(value);
                if (!value.isEmpty()) liveCoFields_.insert(field);
            };
            const auto all = offsets.value("coall");
            const int common = all.toInt(51);
            const bool uniform = std::all_of(perCore.cbegin(), perCore.cend(), [first = perCore.first()](int value) {
                return value == first;
            });
            if ((uniform && common != perCore.first()) || (!uniform && !all.isNull())) {
                unavailable(tr("The helper returned inconsistent all-core and per-core offsets."));
                return;
            }
            QMap<int, QList<int>> answered;
            for (auto it = perCore.cbegin(); it != perCore.cend(); ++it) answered[it.key().first] << it.key().second;
            ryzen::rememberSmuSlots(answered);
            updateParked();  // whether list position and slot agree
            fillingFields_ = true;
            if (all.isNull()) coall_->setPlaceholderText(tr("Mixed"));
            setValue(coall_, uniform ? QString::number(common) : QString());
            for (const Slot &slot : std::as_const(slots_)) {
                const auto it = perCore.constFind(qMakePair(slot.ccd, slot.slot));
                if (it != perCore.cend()) slot.disable->setChecked(false);  // a core that answers is applied as shown
                setValue(slot.entry, it == perCore.cend() ? QString() : QString::number(it.value()));
            }
            fillingFields_ = false;
            coallEdited_ = slotsEdited_ = false;
            liveNote_->hide();
            loadedName_.clear();
            loadedState_ = {};
            if (profileCombo_->currentData().toString() == picked) showActiveProfile(perCore);  // else chosen during the read
            liveCoRefresh_->setToolTip(tr("Active offsets read from the processor. Click to refresh."));
            log(tr("Active Curve Optimizer offsets read from the processor."), "ok");
            liveReadToken_ = token;
            liveReadSuspend_ = suspend;
        }, PKEXEC_TIMEOUT_MS);
}

RyzenTab::~RyzenTab() { stopMsrStream(); }

void RyzenTab::updateParked() {
    // The layout was read once at construction; hot-plug (park, SMT) or an early start can leave
    // it stale. Re-read it; the CPU->CCD mapping comes from L3 ids only, never from CPPC.
    {
        const ryzen::Layout fresh = ryzen::detect();
        if (fresh.ccdCount == layout_.ccdCount) layout_ = fresh;
    }
    const QList<int> parked = ryzen::parkedCpus();
    parkedNow_.clear();
    for (int ccd = 0; ccd < ccdCount_; ++ccd) {
        QList<int> cpus;
        for (const auto &pc : layout_.cores.value(ccd)) cpus << pc.cpus;
        const bool isParked = !parked.isEmpty() && !cpus.isEmpty()
                              && std::all_of(cpus.begin(), cpus.end(), [&](int c) { return parked.contains(c); });
        if (isParked) parkedNow_.insert(ccd);
        if (QWidget *card = ccdColumns_.value(ccd)) {
            card->setEnabled(!isParked);
            card->setToolTip(isParked ? tr("CCD%1 is parked (offline) by Optimizations. Its offsets are kept in the "
                                                       "profile. Per-core offsets cannot be applied until it is back online.").arg(ccd) : QString());
        }
        if (QLabel *t = ccdTitles_.value(ccd))
        {
            const QString name = isParked ? ccdName(ccd) + QStringLiteral("  · ") + tr("parked") : ccdName(ccd);
            const qsizetype cut = name.indexOf(QStringLiteral(" · "));  // the die in the title font, the rest small
            t->setText(!theme::experimentalEnabled() || cut < 0 ? name
                : QStringLiteral("%1&nbsp; <span style='font-size:8pt; font-weight:400;'>%2</span>").arg(name.left(cut), name.mid(cut + 3).trimmed().toHtmlEscaped()));
        }
        for (const Slot &s : std::as_const(slots_)) {
            if (s.ccd != ccd) continue;
            s.row->setToolTip(tr("Fixed SMU slot %1 of CCD%2 (hardware addressing, not the OS core id)\n").arg(s.slot).arg(ccd) +
                              slotHint(layout_, ccd, s.slot));
        }
    }
    QStringList unmapped;
    for (int ccd = 0; ccd < ccdCount_; ++ccd) if (!slotsMapped(layout_, ccd)) unmapped << QStringLiteral("CCD%1").arg(ccd);
    mapNote_->setText(tr("%1: a core is missing or offline, so SMU slots cannot be matched to CPUs. "
                         "CPPC, MHz, V and W are not shown for its slots.").arg(unmapped.join(QStringLiteral(", "))));
    mapNote_->setVisible(!unmapped.isEmpty());
    if (!unmapped.isEmpty()) mapNote_->parentWidget()->show();
    else if (mapNote_->parentWidget()->layout()->count() == 1) mapNote_->parentWidget()->hide();
    updateCoreNote();
    refreshWriteButtons();
    refreshCppc();
}

QString RyzenTab::ccdName(int ccd) const {
    // Name the die by hardware identity: on X3D parts the V-Cache CCD has the larger L3.
    const int kib = layout_.l3Kib.value(ccd);
    int lo = INT_MAX, hi = 0;
    for (int v : layout_.l3Kib) { lo = std::min(lo, v); hi = std::max(hi, v); }
    if (!kib) return QStringLiteral("CCD%1").arg(ccd);
    const QString size = QStringLiteral("%1 MB L3").arg(kib / 1024);
    return layout_.l3Kib.size() >= 2 && hi > lo && kib == hi ? QStringLiteral("CCD%1 · V-Cache · %2").arg(ccd).arg(size)
                                                            : QStringLiteral("CCD%1 · %2").arg(ccd).arg(size);
}

// Where the per-core rank snapshots (below) are kept. Keyed by BIOS version + CPU model: a
// firmware update or another CPU can re-rank the cores. Slot keys ("ccd.slot") survive SMT
// on/off and CPU renumbering.
static QString guiIni() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini");
}
static QString cppcBaseKey() {
    static const QString key = [] {
        QString k = sysinfo::dmi(QStringLiteral("bios_version")).value_or(QStringLiteral("unknown")) + '_' +
                    sysinfo::cpuModel().value_or(QStringLiteral("cpu"));
        k.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
        return QStringLiteral("ryzen/cppc_freq/") + k;
    }();
    return key;
}

// True if `snap` and `live` rank the cores of one CCD the same way. A mode switch lifts or lowers a
// CCD's ranks and may clip the best ones to one value (ties), but never swaps two cores: a strict
// order in one with the opposite strict order in the other means the record is from another
// firmware state, and it is dropped.
static bool sameOrder(const QList<std::optional<int>> &live, const QList<std::optional<int>> &snap) {
    if (live.size() != snap.size()) return false;
    for (int i = 0; i < live.size(); ++i)
        for (int j = 0; j < live.size(); ++j)
            if (live[i] && live[j] && snap[i] && snap[j] && *live[i] > *live[j] && *snap[i] < *snap[j]) return false;
    return true;
}

void RyzenTab::refreshCppc() {
    // highest_perf is live: amd_x3d_mode, prefcore and firmware rewrite it at runtime, so it is
    // re-read on every refresh instead of being trusted from construction time.
    //
    // X3D parts: amd_x3d_vcache's mode decides which CCD firmware ranks first. "frequency" is
    // the firmware's own ranking (frequency CCD first, as on a part without the driver);
    // "cache" re-ranks the V-Cache CCD above it. How (offset, clip, re-scale) is firmware's
    // business and differs between parts, so nothing is computed from the numbers. The column
    // always shows the frequency-mode ranking: read live in frequency mode (and recorded once it
    // is stable for two reads), shown from that record in cache mode. Without the driver, on
    // non-X3D parts or before the first record, the live value is shown as read.
    QString mode;
    const QDir drv(QStringLiteral("/sys/bus/platform/drivers/amd_x3d_vcache"));
    for (const QString &d : drv.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        if (auto m = pp::readText(drv.filePath(d) + "/amd_x3d_mode")) { mode = m->trimmed(); break; }

    int lo = INT_MAX, hi = 0;
    for (int v : std::as_const(layout_.l3Kib)) { lo = std::min(lo, v); hi = std::max(hi, v); }
    const bool x3d = layout_.l3Kib.size() >= 2 && hi > lo;
    const bool known = x3d && (mode == QLatin1String("cache") || mode == QLatin1String("frequency"));
    const bool reference = known && mode == QLatin1String("frequency");  // live = the ranking we show
    const bool remap = known && mode == QLatin1String("cache");          // live differs: use the record

    QSettings st(guiIni(), QSettings::IniFormat);
    QJsonObject base = known ? QJsonDocument::fromJson(st.value(cppcBaseKey()).toByteArray()).object() : QJsonObject();
    bool dirty = false;
    const bool modeSteady = !mode.isEmpty() && mode == cppcPrevMode_;
    auto complete = [](const QList<std::optional<int>> &l) {
        return !l.isEmpty() && std::all_of(l.begin(), l.end(), [](const auto &v) { return v.has_value(); });
    };

    // Pass 1: live ranks of every CCD (+ the frequency-mode record).
    QMap<int, QList<std::optional<int>>> liveOf, snapOf;
    for (int ccd = 0; ccd < ccdCount_; ++ccd) {
        auto &cores = layout_.cores[ccd];
        QList<std::optional<int>> live, snap;
        for (int i = 0; i < cores.size(); ++i) {
            auto &c = cores[i];
            if (parkedNow_.contains(ccd)) c.highestPerf.reset();
            else {
                bool ok = false;
                const int hp = pp::readText(QStringLiteral("/sys/devices/system/cpu/cpu%1/acpi_cppc/highest_perf").arg(c.cpus.first()))
                                   .value_or(QString()).toInt(&ok);
                c.highestPerf = ok ? std::optional(hp) : std::nullopt;
            }
            live << c.highestPerf;
            const QJsonValue b = base.value(QStringLiteral("%1.%2").arg(ccd).arg(i));
            snap << (b.isDouble() ? std::optional(b.toInt()) : std::nullopt);
        }
        if (reference && complete(live) && modeSteady && live == cppcPrevLive_.value(ccd)) {
            // Frequency mode and unchanged since the last read: record it (breaks cache-mode ties).
            for (int i = 0; i < live.size(); ++i)
                if (snap[i] != live[i]) { base[QStringLiteral("%1.%2").arg(ccd).arg(i)] = *live[i]; dirty = true; }
            snap = live;
        }
        cppcPrevLive_[ccd] = live;
        liveOf[ccd] = live;
        snapOf[ccd] = snap;
    }
    // Cache mode reverses which CCD firmware ranks first. The frequency-mode view is that reversed
    // back: each CCD keeps its own core order and takes the other CCD's set of rank values (its
    // k-th best core gets the other CCD's k-th best value). Needs both CCDs read, same core count.
    const bool swap = remap && ccdCount_ == 2 && complete(liveOf.value(0)) && complete(liveOf.value(1))
                      && liveOf.value(0).size() == liveOf.value(1).size();

    // Pass 2: what each slot shows.
    for (int ccd = 0; ccd < ccdCount_; ++ccd) {
        const QList<std::optional<int>> live = liveOf.value(ccd);
        QList<std::optional<int>> snap = snapOf.value(ccd);
        bool useSnap = remap && complete(snap);
        if (useSnap && !sameOrder(live, snap)) {  // stale record (firmware changed): forget it
            for (int i = 0; i < snap.size(); ++i) base.remove(QStringLiteral("%1.%2").arg(ccd).arg(i));
            dirty = true;
            useSnap = false;
        }
        QList<std::optional<int>> shown = useSnap ? snap : live;
        QSet<int> tied;  // cache mode clipped these to one rank: their order is not known yet
        if (!useSnap && swap) {
            QList<int> vals;
            for (const auto &v : liveOf.value(1 - ccd)) vals << *v;
            std::sort(vals.begin(), vals.end(), std::greater<>());
            QList<int> order(live.size());
            std::iota(order.begin(), order.end(), 0);
            std::stable_sort(order.begin(), order.end(), [&](int x, int y) { return *live[x] > *live[y]; });
            for (int k = 0; k < order.size();) {
                int e = k;
                while (e + 1 < order.size() && *live[order[e + 1]] == *live[order[k]]) ++e;
                for (int j = k; j <= e; ++j) {
                    shown[order[j]] = vals[k];
                    if (e > k) tied.insert(order[j]);
                }
                k = e + 1;
            }
        }
        const bool unresolved = remap && !useSnap && !swap;  // cache mode, nothing to map from: live

        QList<int> perf;
        for (const auto &x : shown) if (x) perf << *x;
        std::sort(perf.begin(), perf.end(), std::greater<>());
        // Stars only where the firmware actually ranks (prefcore off: every core reads the same).
        const bool ranked = perf.size() >= 2 && perf.first() != perf.last();
        const int bestCut = ranked ? perf[1] : INT_MAX;
        const bool mapped = slotsMapped(layout_, ccd);
        for (const Slot &s : std::as_const(slots_)) {
            if (s.ccd != ccd) continue;
            const std::optional<int> v = mapped && s.slot < shown.size() ? shown[s.slot] : std::nullopt;
            const std::optional<int> lv = s.slot < live.size() ? live[s.slot] : std::nullopt;
            const bool best = v && *v >= bestCut;
            const bool isTied = tied.contains(s.slot);
            const QString mark = !v ? QString() : unresolved ? QStringLiteral("↑") : isTied ? QStringLiteral("=") : QString();
            s.cppc->setText(v ? mark + QString::number(*v) + (best ? QStringLiteral(" ★") : QString()) : QStringLiteral("–"));
            theme::setLiveSheet(s.cppc, [hasValue=v.has_value(), best] { return QStringLiteral("color:%1;%2 background:transparent;")
                                      .arg(hasValue ? (best ? theme::WARN : theme::FG_DIM) : theme::MUTED, best ? " font-weight:700;" : ""); });
            QString tip = tr("Firmware preferred-core rank (CPPC highest_perf)") +
                          (v ? ": " + QString::number(*v) : QLatin1Char(' ') + tr("(not available)"));
            if (remap && v && lv)
                tip += tr("\nShown as in frequency mode (%1). Live value in cache mode: %2.")
                           .arg(useSnap ? tr("recorded") : tr("CCD rank sets exchanged")).arg(*lv);
            if (isTied)
                tip += tr("\n= cache mode gives these cores the same rank, so their order is not known yet.\n"
                          "One visit to frequency mode (Optimizations) records it.");
            if (unresolved && v)
                tip += tr("\n↑ = live cache-mode value (the other CCD is not readable, e.g. parked).");
            s.cppc->setToolTip(tip + (ranked ? tr("\n★ marks the two best on this CCD.") : tr("\nAll cores report the same rank.")));
        }
    }
    if (dirty) st.setValue(cppcBaseKey(), QJsonDocument(base).toJson(QJsonDocument::Compact));

    if (!mode.isEmpty() && mode != x3dMode_) {
        if (log_ && x3d) log(mode == QLatin1String("cache")
            ? tr("3D V-Cache mode: cache — firmware ranks the V-Cache CCD first. The CPPC column shows it reversed "
                 "back to the frequency-mode view (each CCD keeps its core order and takes the other CCD's ranks).")
            : tr("3D V-Cache mode: %1 — CPPC column shows the live ranking and records it for cache mode.").arg(mode), "cmd");
        x3dMode_ = mode;
    }
    cppcPrevMode_ = mode;
}

// ── live monitor ────────────────────────────────────────────────────────────

/// The first hwmon chip found by `names`, in that order of preference.
static QString findHwmon(const QStringList &names) {
    static QString cached;
    if (!cached.isEmpty() && names.contains(pp::readText(cached + "/name").value_or(QString()))) return cached;
    const QDir d(QStringLiteral("/sys/class/hwmon"));
    const QStringList chips = d.entryList({"hwmon*"}, QDir::Dirs);
    for (const QString &name : names)
        for (const QString &h : chips)
            if (pp::readText(d.filePath(h) + "/name") == name) return cached = d.filePath(h);
    return {};
}

void RyzenTab::monitorTick() {
    if (!monitorShown()) return;
    // Effective clock per CPU: /proc/cpuinfo "cpu MHz" is the kernel's APERF/MPERF sample on
    // x86 (what CoreFreq computes from the same counters), readable without root.
    QHash<int, double> mhz;
    {
        QFile f(QStringLiteral("/proc/cpuinfo"));
        if (f.open(QIODevice::ReadOnly)) {
            int cpu = -1;
            for (const QByteArray &line : f.read(1 << 20).split('\n')) {
                if (line.startsWith("processor")) cpu = line.mid(line.indexOf(':') + 1).trimmed().toInt();
                else if (line.startsWith("cpu MHz") && cpu >= 0) mhz[cpu] = line.mid(line.indexOf(':') + 1).trimmed().toDouble();
            }
        }
    }
    // Parking changes behind this page's back (scene, tray): Apply Per-Core follows it.
    if (ryzen::parkedCpus().isEmpty() != parkedNow_.isEmpty()) updateParked();
    double maxMhz = 0;
    for (const auto &cores : std::as_const(layout_.cores))
        for (const auto &core : cores) for (int c : core.cpus) maxMhz = std::max(maxMhz, mhz.value(c));
    peakMhz_ = std::max(peakMhz_, maxMhz);
    for (const Slot &s : std::as_const(slots_)) {
        const auto cores = layout_.cores.value(s.ccd);
        const ryzen::PhysCore *pc = s.slot < cores.size() && !parkedNow_.contains(s.ccd) && slotsMapped(layout_, s.ccd) ? &cores[s.slot] : nullptr;
        double m = 0;
        if (pc) for (int c : pc->cpus) m = std::max(m, mhz.value(c));
        s.mhz->setText(m > 0 ? QString::number(m, 'f', 0) : QStringLiteral("–"));
        meter(s.mhz, m, peakMhz_);
    }

    // Temperatures: k10temp Tctl + one Tccd per die (CoreFreq reads the same SMU sensors over SMN).
    // zenpower (and zenpower5) replaces k10temp on the same PCI device, with the same labels.
    const QString dash = QStringLiteral("—");
    QString temperature = dash;
    std::optional<double> tctl;
    for (QLabel *l : std::as_const(ccdTemps_)) l->clear();
    if (const QString hw = findHwmon({QStringLiteral("k10temp"), QStringLiteral("zenpower")}); !hw.isEmpty()) {
        for (const QString &lf : QDir(hw).entryList({"temp*_label"}, QDir::Files)) {
            const QString label = pp::readText(hw + '/' + lf).value_or(QString());
            bool ok = false;
            const double t = pp::readText(hw + '/' + QString(lf).replace("_label", "_input")).value_or(QString()).toInt(&ok) / 1000.0;
            if (!ok) continue;
            if (label == QLatin1String("Tctl")) { tctl = t; temperature = QStringLiteral("%1 °C").arg(QLocale().toString(t, 'f', 0)); }
            else if (label.startsWith(QLatin1String("Tccd")))
                if (QLabel *l = ccdTemps_.value(label.mid(4).toInt() - 1)) l->setText(QStringLiteral("%1 °C").arg(t, 0, 'f', 0));
        }
    }
    // Boost (CPB): global knob, or per policy on drivers that only expose that.
    auto boost = pp::readText(QStringLiteral("/sys/devices/system/cpu/cpufreq/boost"));
    if (!boost) boost = pp::readText(QStringLiteral("/sys/devices/system/cpu/cpufreq/policy0/boost"));
    tctl_->setText(temperature);
    if (auto *trace = traces_.value(tctl_)) trace->push(tctl);
    if (auto *trace = traces_.value(peakClock_)) trace->push(maxMhz > 0 ? std::optional(maxMhz) : std::nullopt);
    boost_->setText(boost ? (*boost == "1" ? tr("On") : tr("Off")) : dash);
    if (auto *ring = limitRings_.value(QStringLiteral("Boost"))) {
        const bool on = boost && *boost == "1";
        ring->setValue(on ? 1.0 : 0.0, on ? QStringLiteral("✓") : boost ? QStringLiteral("–") : QString());
    }
    peakClock_->setText(maxMhz > 0 ? QStringLiteral("%1 MHz").arg(QLocale().toString(maxMhz, 'f', 0)) : dash);
    showMsr(msr_);
    refreshCppc();
}

void RyzenTab::showMsr(const QJsonObject &s) {
    // monitorTick() re-shows the last sample at every tick: count limit time only for a new helper sample.
    const bool fresh = &s != &msr_;
    msr_ = s;
    const QJsonObject cpus = s.value("cpus").toObject();
    // Core energy is one counter per core: every sibling reads the same value.
    const auto coreWatts = [&cpus](const ryzen::PhysCore &core) { return cpus.value(QString::number(core.cpus.first())).toObject().value("w"); };
    QHash<int, double> ccdW;
    for (auto it = layout_.cores.cbegin(); it != layout_.cores.cend(); ++it)
        for (const auto &core : it.value())
            if (const auto w = coreWatts(core); w.isDouble() && !parkedNow_.contains(it.key())) {
                ccdW[it.key()] += w.toDouble();
                peakWatts_ = std::max(peakWatts_, w.toDouble());
            }
    for (const Slot &sl : std::as_const(slots_)) {
        const auto cores = layout_.cores.value(sl.ccd);
        const ryzen::PhysCore *pc = sl.slot < cores.size() && !parkedNow_.contains(sl.ccd) && slotsMapped(layout_, sl.ccd) ? &cores[sl.slot] : nullptr;
        double v = 0;
        std::optional<double> w;
        if (pc) {
            for (int c : pc->cpus) v = std::max(v, cpus.value(QString::number(c)).toObject().value("v").toDouble());
            const QJsonValue jw = coreWatts(*pc);
            if (jw.isDouble()) w = jw.toDouble();
        }
        sl.volt->setText(v > 0 ? QString::number(v, 'f', 3) : QStringLiteral("–"));
        sl.watt->setText(w ? QString::number(*w, 'f', 2) : QStringLiteral("–"));
        meter(sl.watt, w.value_or(0), peakWatts_);
    }
    const auto package = s.value("pkg_w");
    packagePower_->setText(package.isDouble() ? QStringLiteral("%1 W").arg(QLocale().toString(package.toDouble(), 'f', 1))
                                             : QStringLiteral("—"));
    for (auto it = ccdPowers_.cbegin(); it != ccdPowers_.cend(); ++it) {
        const bool available = ccdW.contains(it.key());
        it.value()->setVisible(available);
        if (available) it.value()->setText(tr("Core total %1 W").arg(QLocale().toString(ccdW.value(it.key()), 'f', 1)));
    }
    QMap<QString, QString> readings;
    QMap<QString, double> shares;  // % of each limit in use
    QStringList powerLimits;

    QStringList details;
    if (s.contains("error"))
        details << QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::DANGER, s.value("error").toString().toHtmlEscaped());
    // Limit reasons (SMU PM table through ryzen_smu): which limit is holding the clocks right now, and
    // how many seconds each one has held them since the monitor started.
    const QJsonObject pm = s.value("pm").toObject();
    if (!pm.isEmpty()) {
        QStringList binding;
        for (const auto &item:pm.value("dptc").toArray()) {
            const auto entry=item.toObject();
            if (entry.value("headroom_w").isDouble())
                details << tr("%1 headroom %2 W").arg(entry.value("name").toString().toHtmlEscaped())
                    .arg(entry.value("headroom_w").toDouble(),0,'f',1);
        }
        const auto limitsArray = pm.value("limits").toArray();
        for (const QJsonValue &v : limitsArray) {
            const QJsonObject l = v.toObject();
            const QString n = l.value("name").toString();
            const bool at = l.value("pct").toDouble() >= LIMIT_PCT;
            if (at && fresh) limitSecs_[n] += streamMs_ / 1000.0;
            if (at) binding << n;
            const QString unit = l.value("unit").toString();
            const QString value = QStringLiteral("%1 / %2 %3")
                .arg(l.value("value").toDouble(), 0, 'f', 0).arg(l.value("limit").toDouble(), 0, 'f', 0).arg(unit);
            shares[n] = l.value("pct").toDouble();
            if (unit == QLatin1String("W")) powerLimits << n + QStringLiteral("  ") + value;
            if (theme::experimentalEnabled()) {
                readings[n] = QStringLiteral("<span style='color:%1'>%2</span><span style='font-size:9pt; font-weight:400; color:%3'> / %4 %5</span>")
                    .arg(at ? theme::WARN : theme::FG).arg(l.value("value").toDouble(), 0, 'f', 0).arg(theme::FG_DIM)
                    .arg(l.value("limit").toDouble(), 0, 'f', 0).arg(unit.toHtmlEscaped());
                continue;
            }
            readings[n] = at ? QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::WARN, value.toHtmlEscaped())
                             : value.toHtmlEscaped();
        }
        if (!readings.contains(QStringLiteral("PPT")) && readings.contains(QStringLiteral("PPT fast"))) {
            readings[QStringLiteral("PPT")] = readings.value(QStringLiteral("PPT fast"));
            shares[QStringLiteral("PPT")] = shares.value(QStringLiteral("PPT fast"));
        }
        if (!limitsArray.isEmpty()) {
            QString limits = QStringLiteral("<b style='color:%1'>%2</b>").arg(
                binding.isEmpty() ? theme::OK : theme::WARN,
                binding.isEmpty() ? tr("none binding") : tr("held by %1").arg(binding.join('+').toHtmlEscaped()));
            QStringList held;
            for (auto it = limitSecs_.cbegin(); it != limitSecs_.cend(); ++it)
                if (it.value() >= 1) held << QStringLiteral("%1 %2 s").arg(it.key().toHtmlEscaped()).arg(it.value(), 0, 'f', 0);
            if (!held.isEmpty()) limits += QStringLiteral(" · ") + tr("at limit since start: %1").arg(held.join(QStringLiteral(", ")));
            details << limits;
        } else if (pm.contains("error")) {
            const auto error = pm.value("error").toString().toHtmlEscaped();
            const auto version = pm.value("version").toString().toHtmlEscaped();
            details << tr("Limits: %1").arg(version.isEmpty() ? error : tr("%1 (PM table %2)").arg(error, version));
        }
    }
    for (auto it = limitReadings_.cbegin(); it != limitReadings_.cend(); ++it)
        it.value()->setText(readings.value(it.key(), QStringLiteral("—")));
    for (auto it = limitRings_.cbegin(); it != limitRings_.cend(); ++it) {
        if (it.key() == QLatin1String("Boost")) continue;  // monitorTick()
        const bool known = shares.contains(it.key());
        const double share = shares.value(it.key());
        it.value()->setInk(share >= LIMIT_PCT ? theme::DANGER : it.key() == QLatin1String("THM") || share >= LIMIT_PCT - 10 ? theme::WARN : theme::ACCENT);
        it.value()->setValue(known ? std::optional(share / 100) : std::nullopt, known ? QStringLiteral("%1%").arg(qRound(share)) : QString());
    }
    if (fresh) {
        if (auto *trace = traces_.value(packagePower_)) trace->push(package.isDouble() ? std::optional(package.toDouble()) : std::nullopt);
    }
    limitReadings_.value(QStringLiteral("PPT"))->setToolTip(powerLimits.join(QLatin1Char('\n')));
    monitorDetails_->setText(details.join(limitRings_.isEmpty() ? QStringLiteral("<br>") : QStringLiteral("&nbsp;&nbsp;·&nbsp; ")));
    if (readings_) {  // the line keeps its place while the monitor is on: the pages below must not move
        if (details.isEmpty()) monitorDetails_->setText(QStringLiteral("&nbsp;"));
        monitorDetails_->setVisible(msrOn_->isChecked());
    } else monitorDetails_->setVisible(!details.isEmpty());
}

void RyzenTab::toggleRecording() {
    if (recording_) {
        stopRecording();
        log(tr("Ryzen recording saved."), "ok");
        return;
    }
    if (!msrStream_ || !msrGotSample_) {
        log(tr("Wait for the VID + power monitor to receive a sample before recording."), "err");
        return;
    }
    const auto name = QStringLiteral("centurion-ryzen-%1.csv")
        .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")));
    const auto jsonFilter = tr("JSON Lines files (*.jsonl)");
    QString selectedFilter;
    auto path = QFileDialog::getSaveFileName(this, tr("Record Ryzen telemetry"),
        QDir::home().filePath(name), tr("CSV files (*.csv)") + QStringLiteral(";;") + jsonFilter, &selectedFilter, QFileDialog::DontConfirmOverwrite);
    if (path.isEmpty() || !isVisible() || !msrOn_->isChecked() || !msrStream_) return;
    const bool json = path.endsWith(QLatin1String(".jsonl"), Qt::CaseInsensitive)
        || (selectedFilter == jsonFilter && QFileInfo(path).suffix().isEmpty());
    if (QFileInfo(path).suffix().isEmpty()) path += json ? QStringLiteral(".jsonl") : QStringLiteral(".csv");
    auto *file = new QFile(path, this);
    const QByteArray header = "utc,sample,stream_ms,metric,cpu_or_limit,value,limit,unit\n";
    if (!file->open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        (!json && (file->write(header) != header.size() || !file->flush()))) {
        log(tr("Could not create the Ryzen recording. %1").arg(file->errorString()), "err");
        delete file;
        return;
    }
    recording_ = file;
    recordingJson_ = json;
    recordingSample_ = 0;
    recordButton_->setText(tr("Stop recording"));
    log(tr("Recording Ryzen telemetry."), "ok");
}

void RyzenTab::stopRecording() {
    if (!recording_) return;
    delete recording_;
    recording_ = nullptr;
    recordButton_->setText(tr("Record telemetry…"));
    refreshRecordButton();
}

void RyzenTab::recordSample(const QJsonObject &sample) {
    if (!recording_) return;
    const QString stamp = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    if (recordingJson_) {
        auto row = sample;
        row.insert(QStringLiteral("utc"), stamp);
        row.insert(QStringLiteral("sample"), static_cast<qint64>(++recordingSample_));
        const QByteArray line = QJsonDocument(row).toJson(QJsonDocument::Compact) + '\n';
        if (recording_->write(line) != line.size() || !recording_->flush()) {
            const QString error = recording_->errorString();
            stopRecording();
            log(tr("Ryzen recording stopped. %1").arg(error), "err");
        }
        return;
    }
    const QString sequence = QString::number(++recordingSample_);
    const auto number = [](const QJsonValue &v) {
        return v.isDouble() ? QString::number(v.toDouble(), 'g', 15) : QString();
    };
    const QString elapsed = number(sample.value("t_ms"));
    QByteArray rows;
    const auto append = [&](const QString &metric, QString label, const QJsonValue &value,
                            const QJsonValue &limit, QString unit) {
        label.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        unit.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        const QStringList row{stamp, sequence, elapsed, metric, '"' + label + '"',
                              number(value), number(limit), '"' + unit + '"'};
        rows += row.join(QLatin1Char(',')).toUtf8() + '\n';
    };
    append(QStringLiteral("package_power"), {}, sample.value("pkg_w"), {}, QStringLiteral("W"));
    const auto cpus = sample.value("cpus").toObject();
    for (auto it = cpus.begin(); it != cpus.end(); ++it) {
        const auto cpu = it.value().toObject();
        append(QStringLiteral("core_vid"), it.key(), cpu.value("v"), {}, QStringLiteral("V"));
        append(QStringLiteral("core_power"), it.key(), cpu.value("w"), {}, QStringLiteral("W"));
    }
    for (const auto &entry : sample.value("pm").toObject().value("limits").toArray()) {
        const auto limit = entry.toObject();
        append(QStringLiteral("smu_limit"), limit.value("name").toString(), limit.value("value"),
               limit.value("limit"), limit.value("unit").toString());
    }
    if (recording_->write(rows) != rows.size() || !recording_->flush()) {
        const QString error = recording_->errorString();
        stopRecording();
        log(tr("Ryzen recording stopped. %1").arg(error), "err");
    }
}

void RyzenTab::startMsrStream() {
    if (msrStream_ || qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) return;
    QString pkexec;
    for (const char *c : {"/usr/bin/pkexec", "/bin/pkexec"})
        if (QFileInfo(QString::fromLatin1(c)).isFile()) { pkexec = QString::fromLatin1(c); break; }
    if (pkexec.isEmpty() || !QFileInfo(helperPath()).isFile()) { showMsr({{"error", tr("pkexec or ryzen-co-helper not found")}}); return; }
    // Parented to the app, not the tab: once pkexec has exec'd the root helper we cannot kill
    // it (EPERM), and a QProcess destructor would block the GUI waiting for it. Closing stdin
    // makes it exit within one interval.
    auto *p = new QProcess(QCoreApplication::instance());
    consolelog::watch(p);
    msrStream_ = p;
    msrGotSample_ = false;
    streamMs_ = refreshrate::ms(refreshrate::Group::Processor, MONITOR_MS);
    limitSecs_.clear();
    p->setProgram(pkexec);
    p->setArguments({helperPath()});
    p->setProcessChannelMode(QProcess::SeparateChannels);
    connect(p, &QProcess::readyReadStandardOutput, this, [this, p] {
        while (p->canReadLine()) {
            const QJsonObject o = QJsonDocument::fromJson(p->readLine(1 << 20)).object();
            if (o.isEmpty() || o.value("stream_end").toBool()) continue;
            if (!o.value("ok").toBool()) {
                const QString err = o.value("error").toString();
                showMsr({{"error", err.startsWith(QLatin1String("unknown op")) ? tr("installed ryzen-co-helper predates the monitor — reinstall")
                                                                              : err}});
                continue;
            }
            msrGotSample_ = true;
            recordSample(o);
            showMsr(o);
        }
        if (p->bytesAvailable() > (1 << 20)) p->readAll();  // runaway without newlines: drop
    });
    // Context is `p` (it outlives the tab); `self` guards every touch of the tab.
    QPointer<RyzenTab> self(this);
    connect(p, &QProcess::finished, p, [self, this, p](int code, QProcess::ExitStatus) {
        p->deleteLater();
        if (!self || msrStream_ != p) return;  // tab gone, or stopped on purpose
        msrStream_ = nullptr;
        if (!msrGotSample_) stopRecording();
        if (!msr_.contains("error")) showMsr({});  // the last sample is no longer live
        if (!msrGotSample_ && (code == 126 || code == 127)) {
            showMsr({{"error", code == 126 ? tr("authorization dismissed") : tr("polkit did not authorize the monitor")}});
            return;  // no re-prompt loop; untick and tick again to retry
        }
        // The helper's 4 h ceiling (or a crash after samples): carry on if still wanted.
        if (msrGotSample_ && msrOn_->isChecked() && monitorShown())
            QTimer::singleShot(MONITOR_MS, this, [this] {
                if (msrOn_->isChecked() && monitorShown()) startMsrStream();
            });
    });
    connect(p, &QProcess::errorOccurred, p, [self, this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        if (self && msrStream_ == p) {
            msrStream_ = nullptr;
            stopRecording();
        }
        p->deleteLater();
    });
    p->start();
    p->write(QJsonDocument(QJsonObject{{"op", "monitor_stream"}, {"params", QJsonObject{{"interval_ms", streamMs_}, {"limits", true}}}})
                 .toJson(QJsonDocument::Compact) + '\n');
}

void RyzenTab::stopMsrStream() {
    stopRecording();
    msr_ = {};  // the last sample is no longer live
    if (!msrStream_) return;
    QProcess *p = msrStream_;
    msrStream_ = nullptr;
    disconnect(p, &QProcess::readyReadStandardOutput, this, nullptr);
    p->closeWriteChannel();  // helper sees EOF and exits; finished() deletes it
    if (p->state() == QProcess::Starting) p->kill();
}
