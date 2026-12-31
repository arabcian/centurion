#include "pageparts.h"
#include "experimentalui.h"
#include "dials.h"
#include "glyphs.h"
#include "guisettings.h"
#include "insights.h"
#include "healthtab.h"
#include "uinavigator.h"
#include "pagerefresh.h"
#include "i18n.h"
#include "monitorstatus.h"
#include "healthsampler.h"
#include "perfprobe.h"
#include <climits>
#include "kernelwalltime.h"
#include "backuppage.h"
#include "batterypage.h"
#include "notifydialog.h"
#include "notifyprefs.h"
#include "coolingpage.h"
#include "consolelog.h"
#include "consolepage.h"
#include "curvepage.h"
#include "eventinfo.h"
#include "diagsources.h"
#include "diagnostichistory.h"
#include "sleeppage.h"
#include "klogpage.h"
#include "kmsgwake.h"
#include "kernelparamspage.h"
#include "testingpage.h"
#include "lazywidget.h"
#include "dgpupage.h"
#include "blocklog.h"
#include "netpage.h"
#include "overviewpage.h"
#include "smartpage.h"
#include "charts.h"
#include "userhelper.h"

#include "privileged.h"
#include "operationevents.h"
#include "sysinfo.h"
#include "systeminfopage.h"
#include "systools.h"
#include "diagnosticspage.h"
#include "advanceddiagnostics.h"
#include "theme.h"
#include "wraprow.h"
#include "workspacestate.h"
#include "toolcatalog.h"

#include <QDateTime>
#include <utility>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTextBrowser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>
#include <ctime>
#include <QSocketNotifier>
#include <QTabWidget>
#include <QStackedWidget>
#include <QLineEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QSplitter>
#include <QSet>
#include <QFont>
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QTimer>
#include <QThreadPool>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QSignalBlocker>
#include <QGridLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QKeySequence>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QToolButton>
#include <algorithm>
#include <limits>

#include <cerrno>
#include <cstring>
#include <memory>
#include <functional>
#include <utility>
#include <fcntl.h>
#include <unistd.h>

static constexpr int DEBOUNCE_MS = 1500;     // one scan for a burst of kernel lines
static constexpr double GROUP_US = 300e6;    // the same event again within 5 minutes is one row (kernel µs)
static constexpr int POLL_ROOT_MS = 300000;  // restricted kernel log: pkexec, rarely
static constexpr int MAX_ROWS = 500;
static constexpr qint64 LOG_MAX_BYTES = 8 << 20;  // then health.log -> health.log.1
static constexpr qint64 TAIL_BYTES = 512 << 10;    // resume point: only the tail is scanned (same as KlogPage)

// Roles of the rail's rows, beside Qt::UserRole (the page key) and the heading's own + 1 and + 2.
static constexpr int PAGE_NAME = Qt::UserRole + 3;  // the page's name; the row's text may carry a count
static constexpr int GROUP_ID = Qt::UserRole + 4;   // "hardware", the same in every language

static QString helperPath() { return privileged::helperPath(QStringLiteral("tune-profile-helper")); }

static const char *levelColor(const QString &l) {
    if (l == QLatin1String("critical")) return theme::DANGER;
    if (l == QLatin1String("error")) return theme::WARN;
    return theme::FG_DIM;
}

static QString levelGlyph(const QString &l) {
    if (l == QLatin1String("critical")) return QStringLiteral("missing");
    return l == QLatin1String("error") ? QStringLiteral("notice") : QStringLiteral("bell");
}

static QSettings guiSettings() {
    return QSettings(guisettings::file(), QSettings::IniFormat);
}

// Collapsed System Tools groups live only for the running session: every start begins with all
// groups collapsed and nothing is written to disk.
static QStringList &collapsedToolGroups() {
    static QStringList ids = [] {
        QStringList all;
        for (const auto area : toolcatalog::areas()) all << QString::number(int(area));
        return all;
    }();
    return ids;
}

static QString uptime(quint64 us) {
    const quint64 s = us / 1000000;
    return QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0'));
}

// The pictures of the pages, the tool areas and the tools (glyphs.h).
static QString pageGlyph(const QString &key) {
    static const QHash<QString, const char *> GLYPHS = {
        {QStringLiteral("overview"), "overview"}, {QStringLiteral("sysinfo"), "chip"}, {QStringLiteral("diagnostics"), "lens"}, {QStringLiteral("investigations"), "checklist"},
        {QStringLiteral("evidence"), "clock"}, {QStringLiteral("runtimehealth"), "pulse"}, {QStringLiteral("boot"), "history"},
        {QStringLiteral("monitor"), "bell"}, {QStringLiteral("capabilities"), "plug"}, {QStringLiteral("curves"), "curve"},
        {QStringLiteral("klog"), "list"}, {QStringLiteral("kernelparams"), "sliders"}, {QStringLiteral("console"), "terminal"},
        {QStringLiteral("sleep"), "moon"}, {QStringLiteral("battery"), "battery"}, {QStringLiteral("dgpu"), "card"},
        {QStringLiteral("cooling"), "fan"}, {QStringLiteral("tools"), "wrench"}, {QStringLiteral("smart"), "disk"},
        {QStringLiteral("network"), "shield"}, {QStringLiteral("backup"), "archive"}, {QStringLiteral("testing"), "flask"}};
    return QString::fromLatin1(GLYPHS.value(key, "table"));
}

static QString areaGlyph(toolcatalog::Area area) {
    using A = toolcatalog::Area;
    switch (area) {
    case A::Cpu: return QStringLiteral("cores");
    case A::Graphics: return QStringLiteral("card");
    case A::Storage: return QStringLiteral("disk");
    case A::Network: return QStringLiteral("wifi");
    case A::Power: return QStringLiteral("battery");
    case A::Devices: return QStringLiteral("usb");
    case A::Firmware: return QStringLiteral("shield");
    case A::System: break;
    }
    return QStringLiteral("folder");
}

static QString toolGlyph(const QString &key) {
    static const QHash<QString, const char *> GLYPHS = {
        {QStringLiteral("Memory"), "memory"}, {QStringLiteral("Memory Architecture Explorer"), "ranges"}, {QStringLiteral("DMI"), "chip"},
        {QStringLiteral("NVIDIA module parameters"), "sliders"}, {QStringLiteral("Graphics"), "pulse"}, {QStringLiteral("EDID / VRR"), "display"},
        {QStringLiteral("SMART details"), "overview"}, {QStringLiteral("Storage tuning"), "sliders"}, {QStringLiteral("Network tuning"), "globe"},
        {QStringLiteral("Sensors"), "temp"}, {QStringLiteral("Thermal"), "fan"}, {QStringLiteral("Power Limit Source Map"), "limit"},
        {QStringLiteral("USB-C PD / Charger Inspector"), "plug"}, {QStringLiteral("PCI"), "chip"}, {QStringLiteral("PCIe detail"), "list"},
        {QStringLiteral("PCIe Link Negotiation Lab"), "link"}, {QStringLiteral("Kernel"), "terminal"},
        {QStringLiteral("Kernel Feature & Firmware Check"), "checklist"}, {QStringLiteral("ACPI / WMI Firmware Browser"), "table"},
        {QStringLiteral("Firmware updates"), "sync"}, {QStringLiteral("Security"), "lock"}, {QStringLiteral("Kernel tuning"), "sliders"},
        {QStringLiteral("Hardware snapshot"), "save"}, {QStringLiteral("PipeWire Audio Doctor"), "audio"}};
    const char *own = GLYPHS.value(key);
    return own ? QString::fromLatin1(own) : areaGlyph(toolcatalog::tool(key).area);
}

// A System tool's tooltip: what it shows, then its badges.
static QString toolDescription(QWidget *page, const QString &key) {
    QString tip = page->property("toolAbout").toString();
    const QStringList badges = toolcatalog::badges(toolcatalog::tool(key).flags);
    if (!badges.isEmpty()) tip += (tip.isEmpty() ? QString() : QStringLiteral("\n\n")) + badges.join(QStringLiteral(" · "));
    return tip;
}

// A diagnostic entry is a real, content-sized card.  Using a QPushButton with
// child QLabel layouts caused descriptions to be cropped in compact grid cells:
// QPushButton's own sizeHint does not reliably account for those child layouts.
// This focusable QFrame calculates its height from its label layout and supports
// mouse and keyboard activation without imposing a fixed or maximum height.
class DiagnosticEntryCard final : public QFrame {
public:
    void setActivation(std::function<void()> activation) { activation_ = std::move(activation); }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) event->accept();
        else QFrame::mousePressEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && rect().contains(event->position().toPoint())) {
            event->accept();
            const auto action = activation_;  // the action may navigate away from this card
            if (action) action();
            return;
        }
        QFrame::mouseReleaseEvent(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space) {
            event->accept();
            const auto action = activation_;
            if (action) action();
            return;
        }
        QFrame::keyPressEvent(event);
    }

private:
    std::function<void()> activation_;
};

// One line per page for the navigation's tooltips: what the page answers.
static QString pageAbout(const QString &key) {
    static const QHash<QString, const char *> ABOUT = {
        {QStringLiteral("overview"), QT_TRANSLATE_NOOP("HealthTab", "One card per area with its level, and suggested next steps.")},
        {QStringLiteral("sysinfo"), QT_TRANSLATE_NOOP("HealthTab", "Model, firmware, processor, memory, graphics, displays, drives, network and battery of this computer.")},
        {QStringLiteral("diagnostics"), QT_TRANSLATE_NOOP("HealthTab", "Check a symptom, scan this boot, take live measurements or review earlier boots.")},
        {QStringLiteral("evidence"), QT_TRANSLATE_NOOP("HealthTab", "This boot's faults per component: CPU, kernel, memory, PCIe, disks, file systems, GPUs, thermal, USB, audio, radios and firmware.")},
        {QStringLiteral("investigations"), QT_TRANSLATE_NOOP("HealthTab", "Read-only boot regression, NVMe, USB, sleep, CO, GPU and incident investigations.")},
        {QStringLiteral("monitor"), QT_TRANSLATE_NOOP("HealthTab", "Hardware and driver errors from the kernel, explained, with saved history per day.")},
        {QStringLiteral("boot"), QT_TRANSLATE_NOOP("HealthTab", "Every boot: how it ended, its kernel events, the curves in effect, crash records and patterns.")},
        {QStringLiteral("capabilities"), QT_TRANSLATE_NOOP("HealthTab", "Why a feature is missing: read-only kernel, helper and firmware capability checks.")},
        {QStringLiteral("sleep"), QT_TRANSLATE_NOOP("HealthTab", "Suspend statistics, battery used while asleep, wake sources and why the hardware does not sleep.")},
        {QStringLiteral("battery"), QT_TRANSLATE_NOOP("HealthTab", "Time left, drain per scene, capacity (wear) history and forecast.")},
        {QStringLiteral("dgpu"), QT_TRANSLATE_NOOP("HealthTab", "Whether the discrete GPU sleeps, what keeps it awake and what it costs.")},
        {QStringLiteral("cooling"), QT_TRANSLATE_NOOP("HealthTab", "Does the laptop still cool as well as it did: a repeatable load test against a baseline.")},
        {QStringLiteral("smart"), QT_TRANSLATE_NOOP("HealthTab", "Drive status, temperature, wear, media errors and a wear projection.")},
        {QStringLiteral("network"), QT_TRANSLATE_NOOP("HealthTab", "Connections per program, open ports, blocked Windows programs, traffic per day and rules.")},
        {QStringLiteral("backup"), QT_TRANSLATE_NOOP("HealthTab", "Configuration backups and system images, with defaults for this distribution.")},
        {QStringLiteral("console"), QT_TRANSLATE_NOOP("HealthTab", "The commands Centurion runs and what they print, as in a terminal, with search.")},
        {QStringLiteral("curves"), QT_TRANSLATE_NOOP("HealthTab", "Stability of the CPU/GPU curves: faults seen while each was in effect.")},
        {QStringLiteral("klog"), QT_TRANSLATE_NOOP("HealthTab", "Kernel warnings and errors saved across reboots, with filters and explanations.")},
        {QStringLiteral("tools"), QT_TRANSLATE_NOOP("HealthTab", "Detailed device reports: sensors, CPU, memory, PCI, USB, firmware.")},
        {QStringLiteral("runtimehealth"), QT_TRANSLATE_NOOP("HealthTab", "Disk activity, delays, USB, Wi-Fi and audio, measured while a problem occurs.")},
        {QStringLiteral("testing"), QT_TRANSLATE_NOOP("HealthTab", "Controlled before-and-after experiments for PCIe, NVMe, power limits, WMI and sleep, and presets for their settings.")},
        {QStringLiteral("kernelparams"), QT_TRANSLATE_NOOP("HealthTab", "Live values of kernel settings, scheduler debugfs included (read-only).")},
    };
    const auto it = ABOUT.constFind(key);
    return it == ABOUT.constEnd() ? QString() : HealthTab::tr(it.value());
}

/// The group's heading with its arrow. The manual expansion state is kept while a search temporarily reveals matches.
static void syncHeading(QTreeWidgetItem *group) {
    if (group->parent()) return;
    group->setText(0, (group->isExpanded() ? QStringLiteral("▾  ") : QStringLiteral("▸  "))
                      + group->data(0, Qt::UserRole + 1).toString());
}

HealthTab::HealthTab(QWidget *parent) : QWidget(parent) {
    perfprobe::HealthSpan samplerPerf("health_sampler_ctor");
    sampler_ = new HealthSampler(this);
    samplerPerf.finish();
    perfprobe::HealthSpan uiPerf("health_ui_ctor");
    // A single, searchable navigation tree replaces nested tab bars. All original
    // functional pages remain; tool commands stay lazy until their page is opened.
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *split = new QSplitter(Qt::Horizontal, this);
    split->setChildrenCollapsible(false);
    outer->addWidget(split);
    auto *rail = buildRail();
    split->addWidget(rail);
    split->addWidget(buildPageArea());
    split->setStretchFactor(1, 1);
    split->setSizes({theme::experimentalEnabled() ? 236 : 202, 1290});
    workspace::rememberSplitter(split, workspace::key(theme::experimentalEnabled(), QStringLiteral("health/navigation")));

    connect(navigation_, &QTreeWidget::itemExpanded, this, syncHeading);
    connect(navigation_, &QTreeWidget::itemCollapsed, this, syncHeading);
    auto *general = addGroup(tr("Start"), QStringLiteral("start"));
    auto *hardware = addGroup(tr("Hardware"), QStringLiteral("hardware"));
    auto *maintenance = addGroup(tr("Maintenance"), QStringLiteral("maintenance"));
    auto *advanced = addGroup(tr("Advanced"), QStringLiteral("advanced"));

    overview_ = new OverviewPage(nullptr, rail);
    connect(overview_, &OverviewPage::worstChanged, this, &HealthTab::levelChanged);
    addPage(general, overview_, tr("System Overview"), QStringLiteral("overview"));
    addPage(general, new LazyWidget([this] {
        auto *page = new SystemInfoPage([this](const QString &target) { return targetLabel(target); });
        connect(page, &SystemInfoPage::openTarget, this, [this](const QString &target) { followNavigationTarget(target); });
        return page;
    }), tr("System Information"), QStringLiteral("sysinfo"));
    auto *monitor = new QWidget;
    diagnostics_ = new DiagnosticsPage([this](const QString &target) { return targetLabel(target); });
    addPage(general, diagnostics_, tr("Diagnostics"), QStringLiteral("diagnostics"));
    addPage(general, monitor, tr("Events & Alerts"), QStringLiteral("monitor"));
    monitorItem_ = pageItems_.value(monitor);
    connect(diagnostics_, &DiagnosticsPage::sectionChanged, this, [this](const QString &key) {
        if (pages_->currentWidget() != diagnostics_) return;
        record(QStringLiteral("page:") + key);
        updateRelated(key);
    });
    connect(diagnostics_, &DiagnosticsPage::openTarget, this, [this](const QString &target) { followNavigationTarget(target); });
    connect(overview_, &OverviewPage::triage, this, [this](const QString &category) {
        showDiagnostics(DiagnosticsPage::Findings);
        diagnostics_->startTriage(category);
    });
    addPage(advanced, new LazyWidget([] { return insights::capabilityPage(); }), tr("Feature support"), QStringLiteral("capabilities"));

    auto *curves = new CurvePage;
    curves_ = curves;
    connect(curves, &CurvePage::alert, this, [this](const QString &t, const QString &m) { Q_EMIT alert(notifyprefs::CURVE, QString(), t, m); });
    connect(curves, &CurvePage::curveReset, this, &HealthTab::curveReset);
    connect(this, &HealthTab::fault, curves, &CurvePage::onFault);
    addPage(advanced, curves, tr("Curve Stability"), QStringLiteral("curves"));
    klog_ = new KlogPage;
    addPage(advanced, klog_, tr("Kernel Log"), QStringLiteral("klog"));
    addPage(advanced, new LazyWidget([] { return new KernelParamsPage; }), tr("Kernel Parameters"), QStringLiteral("kernelparams"));
    addPage(advanced, new LazyWidget([] { return new ConsolePage; }), tr("Console"), QStringLiteral("console"));
    addPage(hardware, new LazyWidget([] { return new SleepPage; }), tr("Sleep & Wake"), QStringLiteral("sleep"));
    if (BatteryPage::present()) {
        auto *battery = new BatteryPage;
        connect(battery, &BatteryPage::dgpuAwake, this, &HealthTab::dgpuAwake);
        addPage(hardware, battery, tr("Battery Use"), QStringLiteral("battery"));
    }
    if (DgpuPage::present()) addPage(hardware, new LazyWidget([] { return new DgpuPage; }), tr("dGPU Power"), QStringLiteral("dgpu"));
    cooling_ = new CoolingPage;
    addPage(hardware, cooling_, tr("Cooling"), QStringLiteral("cooling"));

    buildToolDirectory();
    addPage(general, toolDirectory_, tr("System Tools"), QStringLiteral("tools"));

    QWidget *smartTool = addSystemTools();
    if (smartTool) addPage(hardware, smartTool, tr("Drive Health"), QStringLiteral("smart"));
    catalogTimer_ = new QTimer(this);
    catalogTimer_->setSingleShot(true);
    connect(catalogTimer_, &QTimer::timeout, this, &HealthTab::rebuildToolCatalog);
    connect(toolSearch_, &QLineEdit::textChanged, this, [this] {
        toolScroll_->verticalScrollBar()->setValue(0);
        catalogTimer_->start(120);
    });
    // The block log is watched from start-up (tray alerts); the page itself is built when first opened.
    auto *blockLog = new BlockLog(this);
    connect(blockLog, &BlockLog::alert, this, [this](const QString &t, const QString &m) { Q_EMIT alert(notifyprefs::NETWORK, QString(), t, m); });
    addPage(maintenance, new LazyWidget([blockLog] { return new NetPage(blockLog); }), tr("Network Protection"), QStringLiteral("network"));
    backup_ = new BackupPage;
    connect(backup_, &BackupPage::alert, this, [this](const QString &t, const QString &m) { Q_EMIT alert(notifyprefs::BACKUP, QString(), t, m); });
    addPage(maintenance, backup_, tr("Backups"), QStringLiteral("backup"));
    addPage(advanced, new LazyWidget([this] {
        auto *page = new TestingPage;
        connect(page, &TestingPage::openAdapterHistory, this, [this] {
            showDiagnostics(DiagnosticsPage::Findings);
            diagnostics_->showAdapterStability();
        });
        return page;
    }), tr("Misc"), QStringLiteral("testing"));
    addShortcuts();
    connectNavigation();
    // The Health Center always opens on System Overview; the last page is not remembered.
    QTreeWidgetItem *initial = pageItems_.value(overview_);
    general->setExpanded(true);
    initial->parent()->setExpanded(true);
    navigation_->setCurrentItem(initial);
    // currentItemChanged selects the page synchronously; no tool is run in the background. System tools
    // opens on its catalog: the last tool is not reopened (it could run a command or wake the dGPU).
    rebuildToolCatalog();
    connect(&operations::events(), &operations::Events::changed, this, &HealthTab::refreshCoSearchLock);
    connect(pages_, &QStackedWidget::currentChanged, this, &HealthTab::updateCoSearchNotice);
    connect(toolMode_, &QStackedWidget::currentChanged, this, &HealthTab::updateCoSearchNotice);
    connect(toolMode_, &QStackedWidget::currentChanged, this, [this] {
        if (pages_->currentWidget() == toolDirectory_) updateRelated(QStringLiteral("tools"));
    });
    connect(toolPages_, &QStackedWidget::currentChanged, this, &HealthTab::updateCoSearchNotice);
    refreshCoSearchLock();

    connect(overview_, &OverviewPage::openPage, this, [this](const QString &target) {
        followNavigationTarget(QStringLiteral("page:") + target);
    });
    buildEvents(monitor);

    uiPerf.finish();
    perfprobe::HealthSpan monitorPerf("health_monitor_setup");
    debounce_ = new QTimer(this);
    debounce_->setSingleShot(true);
    debounce_->setInterval(DEBOUNCE_MS);
    connect(debounce_, &QTimer::timeout, this, &HealthTab::scan);
    pendingTimer_ = new QTimer(this);
    pendingTimer_->setSingleShot(true);
    connect(pendingTimer_, &QTimer::timeout, this, &HealthTab::flushPendingAlerts);
    timer_ = new QTimer(this);
    timer_->setTimerType(Qt::VeryCoarseTimer);
    connect(timer_, &QTimer::timeout, this, &HealthTab::scan);

    watchKernelLog();
    // Resume point: highest seq of the current boot already in the file, so a
    // restart does not write this boot's history twice.
    {
        savedBoot_ = QString::fromStdString(diagnostichistory::fullBoot(diagsrc::bootId().toStdString()));
        if (!savedBoot_.isEmpty()) {
            const auto tail = diagsrc::savedLog(diagsrc::SavedLog::Health, 10000, TAIL_BYTES);
            for (const auto &record : tail.lines)
                if (record.boot == savedBoot_) savedSeq_ = std::max(savedSeq_, record.seq);
        }
    }
    updateLogInfo();
    QTimer::singleShot(3000, this, &HealthTab::scan);
    // Overview: a first reading once the window is up; later ones on show, on faults and on Refresh.
    QTimer::singleShot(8000, overview_, [o = overview_] { if (o->cards().isEmpty()) o->refresh(); });
    QTimer::singleShot(3500, this, &HealthTab::refreshDays);
    updateSummary();
}

// ── The parts of the page, in the order the constructor builds them ────────────

/// Back, forward, the search and the list of pages.
QWidget *HealthTab::buildRail() {
    const bool studio = theme::experimentalEnabled();
    QWidget *rail = studio ? new QFrame : new QWidget;
    if (studio) rail->setObjectName(QStringLiteral("healthRail"));
    rail->setMinimumWidth(studio ? 200 : 158);
    rail->setMaximumWidth(studio ? 300 : 230);
    auto *railLayout = new QVBoxLayout(rail);
    railLayout->setContentsMargins(6, 7, 5, 6);
    if (studio) railLayout->setContentsMargins(11, 12, 11, 12);
    auto *railTitle = new QLabel(tr("HEALTH CENTER"));
    theme::setLiveSheet(railTitle, [] { return QStringLiteral("color:%1;font-weight:700;letter-spacing:1px;padding:5px").arg(theme::FG_DIM); });
    railLayout->addWidget(railTitle);
    railTitle->setVisible(!theme::experimentalEnabled());  // Studio: the top bar already names the page
    // Back / forward through the pages and tools opened in this session (also Alt+Left / Alt+Right).
    auto *searchRow = new QHBoxLayout;
    searchRow->setSpacing(2);
    back_ = new QToolButton;
    back_->setArrowType(Qt::LeftArrow);
    back_->setAutoRaise(true);
    back_->setToolTip(tr("Back (Alt+Left)"));
    forward_ = new QToolButton;
    forward_->setArrowType(Qt::RightArrow);
    forward_->setAutoRaise(true);
    forward_->setToolTip(tr("Forward (Alt+Right)"));
    back_->setEnabled(false);
    forward_->setEnabled(false);
    connect(back_, &QToolButton::clicked, this, [this] { stepHistory(-1); });
    connect(forward_, &QToolButton::clicked, this, [this] { stepHistory(1); });
    for (auto [keys, delta] : {std::pair{QKeySequence(Qt::ALT | Qt::Key_Left), -1}, std::pair{QKeySequence(Qt::ALT | Qt::Key_Right), 1}}) {
        auto *sc = new QShortcut(keys, this);
        sc->setContext(Qt::WidgetWithChildrenShortcut);
        connect(sc, &QShortcut::activated, this, [this, delta] { stepHistory(delta); });
    }
    navSearch_ = new QLineEdit;
    auto *navSearch = navSearch_;
    if (studio) navSearch->setProperty("pill", true);
    navSearch->setPlaceholderText(tr("Search…"));
    navSearch->setToolTip(tr("Searches page and tool names and the words around them: error codes (Xid 79), symptoms (flicker, overheating), "
                             "parts (fan, battery). Turkish or English. Enter opens the best match."));
    navSearch->setClearButtonEnabled(true);
    navSearch->setObjectName(QStringLiteral("healthNavSearch"));
    searchRow->addWidget(back_);
    searchRow->addWidget(forward_);
    searchRow->addWidget(navSearch, 1);
    railLayout->addLayout(searchRow);
    navigation_ = new QTreeWidget;
    navigation_->setObjectName(QStringLiteral("healthNav"));  // Studio: same current-page marker as the main rail
    navigation_->setHeaderHidden(true);
    navigation_->setRootIsDecorated(false);
    navigation_->setExpandsOnDoubleClick(false);
    navigation_->installEventFilter(this);
    navigation_->setIndentation(0);  // flat list under small-caps headings: an indent strip was painted as a second selection block
    navigation_->setUniformRowHeights(true);
    navigation_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    navigation_->setFrameShape(QFrame::NoFrame);
    navigation_->setStyleSheet(QStringLiteral("QTreeWidget{background:transparent;border:0}QTreeWidget::item{padding:4px 6px}QTreeWidget::branch{background:transparent}"));
    noMatch_ = new QLabel(tr("Nothing matches. Try a part, a symptom or an error code."));
    noMatch_->setWordWrap(true);
    noMatch_->setAlignment(Qt::AlignCenter);
    noMatch_->setProperty("tone", "muted");
    noMatch_->setContentsMargins(6, 10, 6, 0);
    noMatch_->hide();
    railLayout->addWidget(noMatch_);
    railLayout->addWidget(navigation_, 1);
    navSearch->installEventFilter(this);
    connect(navSearch, &QLineEdit::returnPressed, this, &HealthTab::openBestMatch);
    return rail;
}

/// The open page, with the links to related tools above it.
QWidget *HealthTab::buildPageArea() {
    const bool studio = theme::experimentalEnabled();
    auto *pageArea = new QWidget;
    auto *pageLayout = new QVBoxLayout(pageArea);
    pageLayout->setContentsMargins(studio ? 4 : 0, 0, 0, 0);
    pageLayout->setSpacing(studio ? theme::GAP_S : 0);
    coSearchNotice_ = new QLabel(privileged::coSearchUnavailable());
    coSearchNotice_->setProperty("tone", "warn");
    coSearchNotice_->setContentsMargins(8, 4, 8, 4);
    coSearchNotice_->hide();
    pageLayout->addWidget(coSearchNotice_);
    relatedBar_ = new QWidget;
    relatedBar_->setLayout(new QHBoxLayout);
    relatedBar_->layout()->setContentsMargins(8, 4, 8, 0);
    relatedBar_->setVisible(false);
    pageLayout->addWidget(relatedBar_);
    pages_ = new QStackedWidget;
    pageLayout->addWidget(pages_, 1);
    return pageArea;
}

QTreeWidgetItem *HealthTab::addGroup(const QString &label, const QString &id) {
    const bool studio = theme::experimentalEnabled();
    // Which groups the user folded is kept; a search or an opened page unfolds a group only for now.
    const QStringList folded = guiSettings().value(QStringLiteral("health/nav_folded"), QStringList{QStringLiteral("advanced")}).toStringList();
    // Locale-aware: Turkish "Gelişmiş" is "GELİŞMİŞ", not QString::toUpper's "GELIŞMIŞ".
    const QString heading = studio ? label : QLocale(i18n::effective()).toUpper(label);
    auto *group = new QTreeWidgetItem(navigation_, {heading});
    group->setFlags(group->flags() & ~Qt::ItemIsSelectable);
    QFont font = group->font(0);
    font.setBold(true);
    if (!studio) font.setPointSize(std::max(8, font.pointSize() - 1));
    group->setFont(0, font);
    group->setData(0, Qt::UserRole + 1, heading);
    group->setData(0, GROUP_ID, id);
    group->setExpanded(!folded.contains(id));
    syncHeading(group);
    return group;
}

void HealthTab::addPage(QTreeWidgetItem *group, QWidget *page, const QString &label, const QString &key) {
    pages_->addWidget(page);
    auto *item = new QTreeWidgetItem(group, {label});
    item->setData(0, Qt::UserRole, key);
    item->setData(0, PAGE_NAME, label);
    item->setToolTip(0, pageAbout(key));
    glyphs::cell(item, 0, pageGlyph(key));
    pageItems_.insert(page, item);
}

// System tools: a catalog (search, pinned, recent, tools by area) and a tool view with a path back.
// No second navigation tree: the rail stays the only list, and tools keep their LazyWidget (nothing runs
// until a tool is opened by the user).
void HealthTab::buildToolDirectory() {
    toolDirectory_ = new QWidget;
    auto *directoryLayout = new QVBoxLayout(toolDirectory_);
    directoryLayout->setContentsMargins(10, 9, 10, 9);
    directoryLayout->setSpacing(7);
    toolMode_ = new QStackedWidget;
    directoryLayout->addWidget(toolMode_, 1);
    toolMode_->addWidget(buildToolCatalog());
    toolMode_->addWidget(buildToolView());
}

QWidget *HealthTab::buildToolCatalog() {
    auto *catalogView = new QWidget;
    auto *catalogLayout = new QVBoxLayout(catalogView);
    catalogLayout->setContentsMargins(0, 0, 0, 0);
    catalogLayout->setSpacing(7);
    // Keep search in a stable position while the directory itself scrolls. A complete tool can
    // still be opened in one click; browsing never launches commands or wakes the dGPU.
    auto *directoryHeader = new QLabel(tr("System Tools"));
    directoryHeader->setObjectName(QStringLiteral("healthDirectoryTitle"));
    QFont directoryFont = directoryHeader->font();
    directoryFont.setBold(true);
    directoryFont.setPointSize(directoryFont.pointSize() + 4);
    directoryHeader->setFont(directoryFont);
    catalogLayout->addWidget(directoryHeader);
    directoryHeader->setVisible(!theme::experimentalEnabled());  // Studio: the line above every page names it
    auto *directoryHint = new QLabel(tr("Click a tool to open it, or a category to read what its tools do. Opening a tool may start a check."));
    directoryHint->setWordWrap(true);
    directoryHint->setProperty("role", "muted");
    catalogLayout->addWidget(directoryHint);
    toolSearch_ = new QLineEdit;
    toolSearch_->setPlaceholderText(tr("Search by symptom, device or code, e.g. flicker, SSD, Xid 79"));
    toolSearch_->setClearButtonEnabled(true);
    toolSearch_->setObjectName(QStringLiteral("healthToolSearch"));
    toolSearch_->setMinimumHeight(35);
    theme::setLiveSheet(toolSearch_, [] { return QStringLiteral("QLineEdit#healthToolSearch{border:1px solid %1;border-radius:9px;"
                                               "padding:7px 12px;background:%2;}"
                                               "QLineEdit#healthToolSearch:focus{border:1px solid %3;}")
                               .arg(theme::BORDER, theme::WELL, theme::ACCENT); });
    catalogLayout->addWidget(toolSearch_);
    auto *catalogFocus = new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F), this);
    catalogFocus->setContext(Qt::WidgetWithChildrenShortcut);
    connect(catalogFocus, &QShortcut::activated, toolSearch_, [this] {
        showPage(toolDirectory_);
        showToolCatalog();
        toolSearch_->setFocus();
        toolSearch_->selectAll();
    });
    // Filters stay in place as results change, preserving keyboard focus and the search cursor.
    auto *filters = new QHBoxLayout;
    auto *toolScope = new QComboBox;
    toolScope->setObjectName(QStringLiteral("healthToolScope"));
    toolScope->setAccessibleName(tr("Tool filter"));
    toolScope->addItem(tr("All Tools"), QStringLiteral("all"));
    toolScope->addItem(tr("Favorites"), QStringLiteral("pinned"));
    toolScope->addItem(tr("Recent"), QStringLiteral("recent"));
    toolScope->addItem(tr("Read-only"), QStringLiteral("safe"));
    toolScope->addItem(tr("Changes settings"), QStringLiteral("changes"));
    glyphs::items(toolScope, {"wrench", "star", "history", "lock", "sliders"});
    filters->addWidget(toolScope);
    auto *areaBox = new QComboBox;
    areaBox->setObjectName(QStringLiteral("healthToolAreaFilter"));
    areaBox->setAccessibleName(tr("Category"));
    areaBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    areaBox->setMinimumContentsLength(12);
    areaBox->addItem(tr("All categories"), -1);
    glyphs::items(areaBox, {"list"});
    for (const auto area : toolcatalog::areas()) {
        areaBox->addItem(toolcatalog::areaName(area), int(area));
        if (theme::experimentalEnabled()) areaBox->setItemIcon(areaBox->count() - 1, glyphs::icon(areaGlyph(area)));
    }
    filters->addWidget(areaBox, 1);
    groupsButton_ = new QPushButton;
    filters->addWidget(groupsButton_);
    resetTools_ = new QPushButton(tr("Clear filters"));
    glyphs::button(resetTools_, "filter");
    resetTools_->hide();
    filters->addWidget(resetTools_);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        delete filters;
        toolSearch_->setFixedWidth(420);
        toolScope->setMinimumWidth(190);
        areaBox->setFixedWidth(230);
        directoryHint->setAlignment(Qt::AlignCenter);
        catalogLayout->insertWidget(0, (new ActionBar(toolScope, toolSearch_, strip({resetTools_, areaBox, groupsButton_})))->bare(HEAD_ROW));
    } else
    catalogLayout->addLayout(filters);
    auto filterTools = [this, toolScope, areaBox] {
        toolFilter_ = toolScope->currentData().toString();
        toolAreaFilter_ = areaBox->currentData().toInt();
        rebuildToolCatalog();
        toolScroll_->verticalScrollBar()->setValue(0);
    };
    connect(toolScope, &QComboBox::currentIndexChanged, this, filterTools);
    connect(areaBox, &QComboBox::currentIndexChanged, this, filterTools);
    connect(resetTools_, &QPushButton::clicked, this, [this, toolScope, areaBox, filterTools] {
        const QSignalBlocker a(toolScope), b(areaBox);
        toolScope->setCurrentIndex(0);
        areaBox->setCurrentIndex(0);
        toolSearch_->clear();
        filterTools();
        toolSearch_->setFocus();
    });
    connect(groupsButton_, &QPushButton::clicked, this, [this] {
        QStringList &ids = collapsedToolGroups();
        if (ids.isEmpty())
            for (const auto area : toolcatalog::areas()) ids << QString::number(int(area));
        else ids.clear();
        rebuildToolCatalog();
        toolScroll_->verticalScrollBar()->setValue(0);
    });
    toolTerms_ = new QLabel;
    toolTerms_->setWordWrap(true);
    toolTerms_->setProperty("role", "muted");
    toolTerms_->setVisible(false);
    catalogLayout->addWidget(toolTerms_);
    toolScroll_ = new QScrollArea;
    toolScroll_->setWidgetResizable(true);
    toolScroll_->setFrameShape(QFrame::NoFrame);
    toolScroll_->viewport()->installEventFilter(this);  // the number of columns follows the width
    new PageRefresh(toolScroll_->viewport(), this, [this] { rebuildToolCatalog(); });
    catalogLayout->addWidget(toolScroll_, 1);
    if (theme::experimentalEnabled()) catalogLayout->addWidget(directoryHint);
    return catalogView;
}

/// The open tool: its name and marks, the way back, and the star.
QWidget *HealthTab::buildToolView() {
    auto *toolView = new QWidget;
    auto *toolLayout = new QVBoxLayout(toolView);
    toolLayout->setContentsMargins(0, 0, 0, 0);
    toolLayout->setSpacing(4);
    auto *toolBar = pageparts::wrapRow();
    // Same arrow as the rail's Back button, so it reads as "back" without depending on the font.
    auto *allTools = new QToolButton;
    allTools->setArrowType(Qt::LeftArrow);
    allTools->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    allTools->setText(tr("All Tools"));
    allTools->setObjectName(QStringLiteral("allTools"));
    if (!theme::experimentalEnabled()) theme::setLiveSheet(allTools, [] { return QStringLiteral("QToolButton#allTools{background:%1;border:1px solid %2;border-radius:7px;padding:3px 9px 3px 5px}"
                                           "QToolButton#allTools:hover{border-color:%3}").arg(theme::BG3, theme::BORDER, theme::ACCENT); });
    allTools->setToolTip(tr("Back to the tool catalog. The open tool keeps its results."));
    connect(allTools, &QToolButton::clicked, this, [this] { showToolCatalog(); });
    toolBar->addWidget(allTools);
    toolPath_ = new QLabel;
    toolPath_->setWordWrap(true);
    QFont pathFont = toolPath_->font();
    pathFont.setBold(true);
    toolPath_->setFont(pathFont);
    toolBar->addWidget(toolPath_, 1);
    toolBadges_ = new QLabel;
    toolBadges_->setWordWrap(true);
    theme::setLiveSheet(toolBadges_, [] { return QStringLiteral("color:%1").arg(theme::WARN); });
    toolBar->addWidget(toolBadges_);
    toolPin_ = new QPushButton;
    toolPin_->setCheckable(true);
    toolPin_->setToolTip(tr("Favorites are listed at the top of the catalog."));
    connect(toolPin_, &QPushButton::clicked, this, [this] { togglePin(); });
    toolBar->addWidget(toolPin_);
    if (theme::experimentalEnabled()) {
        // The header every Health page has: picture and name in the middle, the way back at the left.
        using namespace pageparts;
        toolName_ = new QLabel;
        toolName_->setProperty("role", "title");
        toolPath_->setFont(font());
        toolPath_->setWordWrap(false);
        toolPath_->setProperty("tone", "muted");
        toolBadges_->setWordWrap(false);
        auto *words = new QWidget;
        auto *lines = new QVBoxLayout(words);
        lines->setContentsMargins(0, 0, 0, 0);
        lines->setSpacing(0);
        lines->addWidget(toolName_);
        lines->addWidget(toolPath_);
        toolTile_ = new dials::GlyphTile(QStringLiteral("wrench"), 40);
        delete toolBar;
        toolLayout->setContentsMargins(8, 4, 8, 0);
        toolLayout->addWidget((new ActionBar(allTools, strip({toolTile_, words}, theme::GAP_M), strip({toolBadges_, toolPin_})))->bare());
    } else
    toolLayout->addLayout(toolBar);
    toolPages_ = new QStackedWidget;
    toolLayout->addWidget(toolPages_, 1);
    return toolView;
}

/// Every tool of the catalog. Returns the drive summary, which gets a page of its own.
QWidget *HealthTab::addSystemTools() {
    QTabWidget toolsRegistry;
    systools::addPages(&toolsRegistry);
    QWidget *smartTool = nullptr;
    while (toolsRegistry.count()) {
        QWidget *page = toolsRegistry.widget(0);
        const QString label = toolsRegistry.tabText(0);
        // Keyed by the page's untranslated name: the tab text is translated.
        const QString key = page->property("toolKey").toString();
        toolsRegistry.removeTab(0);
        // The drive summary is a frequent action: a page of its own in the rail (Drive health).
        if (key == QLatin1String("SMART")) { smartTool = page; continue; }
        addTool(page, label, key);
    }
    return smartTool;
}

/// Search-only shortcuts to individual Diagnostics sections and system tools.
void HealthTab::addShortcuts() {
    toolResults_ = addGroup(tr("Shortcuts"), QStringLiteral("shortcuts"));
    for (const QString &key : {QStringLiteral("investigations"), QStringLiteral("evidence"),
                               QStringLiteral("runtimehealth"), QStringLiteral("boot")}) {
        auto *item = new QTreeWidgetItem(toolResults_, {diagnostics_->tabTitle(DiagnosticsPage::tabForKey(key))});
        item->setData(0, Qt::UserRole, QStringLiteral("page:") + key);
        item->setToolTip(0, targetLabel(QStringLiteral("page:") + key));
        glyphs::cell(item, 0, pageGlyph(key));
    }
    toolResults_->setHidden(true);
    // The group headings use the accent colour in Studio.
    theme::bindPresentation(navigation_, [this] {
        const QColor color(theme::experimentalEnabled() ? theme::ACCENT : theme::MUTED);
        for (int i = 0; i < navigation_->topLevelItemCount(); ++i) navigation_->topLevelItem(i)->setForeground(0, color);
    });
    for (const Tool &t : std::as_const(tools_)) {
        auto *item = new QTreeWidgetItem(toolResults_, {t.label});
        item->setData(0, Qt::UserRole, QStringLiteral("tool:") + t.key);
        item->setToolTip(0, toolDescription(t.page, t.key));
        glyphs::cell(item, 0, toolGlyph(t.key));
        item->setHidden(true);
    }
}

void HealthTab::connectNavigation() {
    connect(navigation_, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *item, QTreeWidgetItem *) {
        if (!item || !item->parent()) return;
        if (item->parent() == toolResults_) return; // moving through search results must not launch tools
        for (auto it = pageItems_.cbegin(); it != pageItems_.cend(); ++it) {
            if (it.value() == item) {
                // Explicitly selecting System tools goes to the directory, not a stale tool.
                // openTool() sets replaying_ while selecting this rail item: keep that tool intact.
                if (it.key() == toolDirectory_ && !replaying_ && toolMode_->currentIndex() != 0)
                    toolMode_->setCurrentIndex(0);
                pages_->setCurrentWidget(it.key());
                const QString key = it.key() == diagnostics_ ? diagnostics_->currentKey()
                                                             : item->data(0, Qt::UserRole).toString();
                updateRelated(key);
                        const Tool *open = it.key() == toolDirectory_ && toolMode_->currentIndex() == 1 ? toolOf(toolPages_->currentWidget()) : nullptr;
                record(open ? QStringLiteral("tool:") + open->key : QStringLiteral("page:") + key);
                break;
            }
        }
    });
    connect(navigation_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item, int) {
        if (!item->parent()) {
            toggleGroup(item);
        } else if (item->parent() == toolResults_) {
            followNavigationTarget(item->data(0, Qt::UserRole).toString());
        } else if (item == pageItems_.value(toolDirectory_) && toolMode_->currentIndex() != 0)
            showToolCatalog();  // clicking the currently selected rail item is also a navigation action
    });
    connect(navSearch_, &QLineEdit::textChanged, this, &HealthTab::filterNavigation);
}

/// Events & Alerts: the summary, the last 30 days, the list with what each event means, and the saved log.
void HealthTab::buildEvents(QWidget *monitor) {
    auto *root = new QVBoxLayout(monitor);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(6);

    root->addWidget(buildUncleanBand());
    connect(diagnostics_, &DiagnosticsPage::previousUnclean, this, [this](const QString &id, qint64 end) {
        bandBoot_ = id;
        const bool show = !id.isEmpty() && guiSettings().value(QStringLiteral("health/dismissed_unclean")).toString() != id;
        if (show) bandText_->setText(end > 0 ? tr("The previous session ended unexpectedly (last seen alive %1).")
                                                   .arg(QDateTime::fromSecsSinceEpoch(end).toString(QStringLiteral("yyyy-MM-dd HH:mm")))
                                             : tr("The previous session ended unexpectedly."));
        band_->setVisible(show);
    });
    QTimer::singleShot(4000, diagnostics_, &DiagnosticsPage::loadBootSummary);
    connect(diagnostics_, &DiagnosticsPage::openKernelLog, this, [this](const QString &bootId) { klog_->showBoot(bootId); showPage(klog_); });

    seenMs_ = guiSettings().value(QStringLiteral("health/seen_ms"), 0).toLongLong();
    auto *top = new QHBoxLayout;
    summary_ = new QLabel;
    summary_->setTextFormat(Qt::RichText);
    summary_->setWordWrap(true);
    QFont monitorFont = summary_->font();
    monitorFont.setBold(true);
    monitorFont.setPointSize(monitorFont.pointSize() + 2);
    summary_->setFont(monitorFont);
    top->addWidget(summary_, 1);
    auto *bScan = new QPushButton(tr("Check now"));
    glyphs::button(bScan, "sync");
    connect(bScan, &QPushButton::clicked, this, &HealthTab::scan);
    top->addWidget(bScan);
    auto *bSeen = review_ = new QPushButton(tr("Mark all reviewed"));
    glyphs::button(bSeen, "ok");
    bSeen->setToolTip(tr("Acknowledge existing event notifications without deleting logs or fixing the underlying causes."));
    connect(bSeen, &QPushButton::clicked, this, &HealthTab::markSeen);
    top->addWidget(bSeen);
    auto *bNotify = new QPushButton(tr("Notifications…"));
    glyphs::button(bNotify, "bell");
    bNotify->setToolTip(tr("Which alerts reach the desktop, and whether they wait for the end of a game."));
    connect(bNotify, &QPushButton::clicked, this, [this] { NotifyDialog(this).exec(); });
    top->addWidget(bNotify);
    top->addWidget(backgroundRecordButton());
    root->addLayout(top);

    scanWarning_ = new QLabel;
    scanWarning_->setWordWrap(true);
    scanWarning_->setVisible(false);
    scanWarning_->setProperty("tone", "danger");
    root->addWidget(scanWarning_);
    source_ = new QLabel;
    source_->setWordWrap(true);
    source_->setProperty("tone", "muted");
    root->addWidget(source_);
    source_->setVisible(false);

    days_ = new DayBars;
    days_->hide();  // no empty strip while there is no saved day to draw
    connect(days_, &DayBars::dayClicked, this, &HealthTab::filterDay);
    root->addWidget(days_);
    dayInfo_ = new QLabel;
    dayInfo_->setWordWrap(true);
    dayInfo_->setProperty("tone", "muted");
    auto *scope = new QHBoxLayout;
    scope->addWidget(dayInfo_, 1);
    componentFilter_ = new QComboBox;
    componentFilter_->addItem(tr("All components"), QString());
    glyphs::items(componentFilter_, {"list"});
    connect(componentFilter_, &QComboBox::currentIndexChanged, this, [this] { applyDayFilter(); });
    scope->addWidget(componentFilter_);
    clearFilters_ = new QPushButton(tr("Clear filters"));
    glyphs::button(clearFilters_, "filter");
    clearFilters_->hide();
    connect(clearFilters_, &QPushButton::clicked, this, [this] {
        const QSignalBlocker blockSearch(eventSearch_), blockLevel(severityFilter_), blockKind(componentFilter_);
        componentFilter_->setCurrentIndex(0);
        eventSearch_->clear();
        severityFilter_->setCurrentIndex(0);
        filterDay(QString());
    });
    scope->addWidget(clearFilters_);
    root->addLayout(scope);

    auto *filterRow = new QHBoxLayout;
    eventSearch_ = new QLineEdit;
    eventSearch_->setClearButtonEnabled(true);
    eventSearch_->setPlaceholderText(tr("Search events, codes or devices…"));
    filterRow->addWidget(eventSearch_, 1);
    severityFilter_ = new QComboBox;
    severityFilter_->addItem(tr("All levels"), QStringLiteral("all"));
    severityFilter_->addItem(tr("Critical"), QStringLiteral("critical"));
    severityFilter_->addItem(tr("Errors"), QStringLiteral("error"));
    severityFilter_->addItem(tr("Warnings / other"), QStringLiteral("other"));
    filterRow->addWidget(severityFilter_);
    technicalEvents_ = new QCheckBox(tr("Technical view"));
    technicalEvents_->setToolTip(tr("Show raw event titles, kernel read mode, PCIe counters and saved-log controls."));
    filterRow->addWidget(technicalEvents_);
    auto *timelineButton = new QPushButton(tr("Incident Timeline…"));
    glyphs::button(timelineButton, "clock");
    timelineButton->setToolTip(tr("Correlate the selected incident with boot-matched sensor and scene history."));
    timelineButton->setEnabled(false);  // until an event is selected
    filterRow->addWidget(timelineButton);
    connect(timelineButton, &QPushButton::clicked, this, [this] {
        QTreeWidgetItem *selected = list_ ? list_->currentItem() : nullptr;
        const QJsonObject event = selected
            ? QJsonDocument::fromJson(selected->data(0, Qt::UserRole).toByteArray()).object()
            : QJsonObject{};
        if (event.isEmpty()) return;
        insights::showIncident(this, tr("Hardware Incident Timeline"), event);
    });
    root->addLayout(filterRow);

    list_ = new QTreeWidget;
    list_->setColumnCount(4);
    list_->setHeaderLabels({tr("When"), tr("Level"), tr("Component"), tr("What Happened")});
    list_->setRootIsDecorated(false);
    list_->setAlternatingRowColors(true);
    list_->setUniformRowHeights(true);
    list_->setSortingEnabled(false);
    list_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    list_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    list_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    list_->header()->setStretchLastSection(true);
    overview_->setEvents(list_->model());
    auto *filterTimer = new QTimer(this);
    filterTimer->setSingleShot(true);
    connect(filterTimer, &QTimer::timeout, this, &HealthTab::applyDayFilter);
    connect(eventSearch_, &QLineEdit::textChanged, this, [filterTimer] { filterTimer->start(90); });
    glyphs::items(severityFilter_, {"list", "missing", "notice", "bell"});
    connect(severityFilter_, &QComboBox::currentIndexChanged, this, [this](int) { applyDayFilter(); });
    connect(technicalEvents_, &QCheckBox::toggled, this, [this](bool technical) {
        source_->setVisible(technical);
        aer_->setVisible(technical);
        for (int i = 0; i < list_->topLevelItemCount(); ++i) {
            auto *item = list_->topLevelItem(i);
            const QJsonObject e = eventOf(item);
            if (!e.isEmpty()) {
                const QString title = item->data(0, Qt::UserRole + 5).toString();
                const int repeats = item->data(0, Qt::UserRole + 6).toInt();
                item->setText(3, (technical ? title : friendlyEvent(e)) +
                                 (repeats > 1 ? tr("  ×%1").arg(repeats) : QString()));
            }
        }
        applyDayFilter();
    });
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(list_, &QTreeWidget::customContextMenuRequested, this, &HealthTab::eventMenu);
    connect(list_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *it, int) {
        const QJsonObject e = eventOf(it);
        if (!e.isEmpty()) explainEvent(e);
        else QMessageBox::information(this, tr("Saved event"), it->toolTip(3));
    });
    // The selected event explained right under the list: what it means, its usual causes, what to do.
    auto *eventSplit = new QSplitter(Qt::Vertical);
    eventSplit->setChildrenCollapsible(true);
    eventSplit->addWidget(list_);
    eventDetail_ = new QTextBrowser;
    eventDetail_->setOpenLinks(false);
    eventDetail_->setPlaceholderText(tr("Select an event to see what it means, its usual causes and what to do."));
    auto *detailPane = new QWidget;
    auto *detailLayout = new QVBoxLayout(detailPane);
    detailLayout->setContentsMargins(0, 0, 0, 0);
    detailLayout->addWidget(eventDetail_, 1);
    eventActions_ = new QWidget;
    eventActions_->setLayout(new QHBoxLayout);
    eventActions_->layout()->setContentsMargins(0, 0, 0, 0);
    eventActions_->setVisible(false);
    detailLayout->addWidget(eventActions_);
    eventSplit->addWidget(detailPane);
    eventSplit->setStretchFactor(0, 3);
    eventSplit->setStretchFactor(1, 2);
    connect(list_, &QTreeWidget::currentItemChanged, this, &HealthTab::showEventDetail);
    connect(list_, &QTreeWidget::currentItemChanged, timelineButton, [timelineButton](QTreeWidgetItem *item) {
        timelineButton->setEnabled(item && !QJsonDocument::fromJson(item->data(0, Qt::UserRole).toByteArray()).object().isEmpty());
    });
    root->addWidget(eventSplit, 1);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        centred({summary_, dayInfo_, source_, scanWarning_});
        eventSearch_->setFixedWidth(420);
        eventSearch_->setProperty("pill", true);
        auto *find = (new ActionBar(strip({componentFilter_, clearFilters_}), eventSearch_, strip({technicalEvents_, severityFilter_})))->bare();
        root->insertWidget(root->indexOf(eventSplit), find);
    }

    aer_ = new QLabel;
    aer_->setWordWrap(true);
    aer_->setTextFormat(Qt::RichText);
    root->addWidget(aer_);
    aer_->setVisible(false);

    auto *technicalPanel = buildSavedLogPanel();
    root->addWidget(technicalPanel);
    technicalPanel->setVisible(false);
    connect(technicalEvents_, &QCheckBox::toggled, technicalPanel, &QWidget::setVisible);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        eventSplit->setMinimumHeight(210);
        finish(root, new ActionBar(bNotify, new Keys(bSeen, primary(bScan), timelineButton), nullptr));
    }
}

/// The previous boot never closed (crash, hang, power cut): one band, dismissible per boot.
QWidget *HealthTab::buildUncleanBand() {
    band_ = new QFrame;
    band_->setVisible(false);
    theme::setLiveSheet(band_, [] { return QStringLiteral("QFrame{background:%1;border:1px solid %2;border-radius:6px}QLabel{border:none}").arg(theme::BG2, theme::DANGER_SOFT); });
    auto *bandRow = new QHBoxLayout(band_);
    bandRow->setContentsMargins(8, 4, 8, 4);
    bandText_ = new QLabel;
    bandText_->setWordWrap(true);
    bandRow->addWidget(bandText_, 1);
    auto *bBandShow = new QPushButton(tr("Show"));
    glyphs::button(bBandShow, "history");
    connect(bBandShow, &QPushButton::clicked, this, [this] { showDiagnostics(DiagnosticsPage::Boots); });
    bandRow->addWidget(bBandShow);
    auto *bBandHide = new QPushButton(tr("Dismiss"));
    glyphs::button(bBandHide, "off");
    connect(bBandHide, &QPushButton::clicked, this, [this] {
        guiSettings().setValue(QStringLiteral("health/dismissed_unclean"), bandBoot_);
        band_->setVisible(false);
    });
    bandRow->addWidget(bBandHide);
    return band_;
}

QPushButton *HealthTab::backgroundRecordButton() {
    auto *bRecord = new QPushButton(tr("Background Record…"));
    glyphs::button(bRecord, "clock");
    bRecord->setObjectName(QStringLiteral("healthBackgroundRecord"));
    bRecord->setToolTip(tr("While you are logged in, a small program records the largest processes, power limit changes and audio errors, also "
                           "while this window is closed. The record stays on this computer."));
    auto *recordMenu = new QMenu(bRecord);
    auto *keep = recordMenu->addAction(tr("Keep the record while the window is closed"));
    keep->setCheckable(true);
    connect(recordMenu, &QMenu::aboutToShow, keep, [keep] { keep->setChecked(healthcenter::collectInBackground()); });
    connect(keep, &QAction::triggered, this, [this](bool on) {
        if (!healthcenter::setCollectInBackground(on))
            QMessageBox::warning(this, tr("Background Record"), tr("Could not save the setting."));
    });
    recordMenu->addAction(tr("Delete the record…"), this, [this] {
        if (QMessageBox::question(this, tr("Background Record"),
                tr("Delete the recorded processes, power limit changes and audio errors? The memory leak, power limit and audio checks start again from nothing.")) != QMessageBox::Yes) return;
        const QStringList stayed = healthcenter::deleteCollected();
        if (!stayed.isEmpty()) QMessageBox::warning(this, tr("Background Record"), tr("Could not delete %1").arg(stayed.join(QStringLiteral(", "))));
    });
    bRecord->setMenu(recordMenu);
    return bRecord;
}

/// Persistent log: every event, across boots, until cleared.
QWidget *HealthTab::buildSavedLogPanel() {
    auto *technicalPanel = new QWidget;
    auto *technicalLayout = new QVBoxLayout(technicalPanel);
    technicalLayout->setContentsMargins(0, 0, 0, 0);
    auto *logRow = new QHBoxLayout;
    logInfo_ = new QLabel;
    logInfo_->setProperty("tone", "muted");
    logRow->addWidget(logInfo_, 1);
    auto *bOpen = new QPushButton(tr("Open saved log"));
    glyphs::button(bOpen, "folder");
    connect(bOpen, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl::fromLocalFile(logPath())); });
    logRow->addWidget(bOpen);
    auto *bClear = new QPushButton(tr("Clear saved log"));
    glyphs::button(bClear, "trash");
    connect(bClear, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Clear saved log"),
                tr("Delete all locally saved kernel errors from previous and current boots?\n"
                   "Events you noted or marked reviewed stay in the Incident notebook.")) != QMessageBox::Yes) return;
        if (const QString err = advanceddiagnostics::keepIncidentEvents(diagsrc::savedEvents()); !err.isEmpty()) {
            logInfo_->setText(tr("The log was not cleared: the noted events could not be kept (%1).").arg(err));
            return;
        }
        const bool cleared = diagsrc::clearSavedLog(diagsrc::SavedLog::Health);
        updateLogInfo();
        refreshDays();
        loadHistoryDay();
        applyDayFilter();
        if (!cleared) logInfo_->setText(tr("Could not clear all saved log files."));
    });
    logRow->addWidget(bClear);
    technicalLayout->addLayout(logRow);
    auto *hint = new QLabel(tr("Technical note: Xid 154 reports recovery, not the original cause. "
                              "Earlier Xid codes, machine checks and PCIe events need contextual diagnosis. "
                              "Right-click an event to open the related tool or inspect its raw log."));
    hint->setWordWrap(true);
    hint->setProperty("tone", "muted");
    technicalLayout->addWidget(hint);
    return technicalPanel;
}

/// Wake only when the kernel logs something. SEEK_END: the start-up scan
/// below covers the history; the notifier only sees new records.
void HealthTab::watchKernelLog() {
    kmsgFd_ = ::open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (kmsgFd_ >= 0) {
        ::lseek(kmsgFd_, 0, SEEK_END);
        auto *n = new QSocketNotifier(kmsgFd_, QSocketNotifier::Read, this);
        auto rate = std::make_shared<std::pair<QElapsedTimer, int>>();
        rate->first.start();
        connect(n, &QSocketNotifier::activated, this, [this, n, rate] {
            drainKmsg();
            if (rate->first.elapsed() > 1000) { rate->first.restart(); rate->second = 0; }
            if (++rate->second > 50) {      // fd stays readable: pause, scan once, resume later
                n->setEnabled(false);
                debounce_->start();
                QTimer::singleShot(5000, n, [this, n, rate] { drainKmsg(); rate->first.restart(); rate->second = 0; n->setEnabled(true); });
            }
        });
    } else {
        needsRoot_ = true;
        curves_->setKernelLog(false);
        timer_->start(POLL_ROOT_MS);
    }
}

HealthTab::~HealthTab() { if (kmsgFd_ >= 0) ::close(kmsgFd_); }

int HealthTab::worstLevel() const { return overview_->worst(); }

QList<QVariantMap> HealthTab::overviewCards() const {
    QList<QVariantMap> out;
    for (const QJsonValue &v : overview_->cards()) out << v.toObject().toVariantMap();
    return out;
}

QList<QVariantMap> HealthTab::eventsSince(quint64 seq) const {
    QList<QVariantMap> out;
    for (const auto &event : sessionEvents_)
        if (event.value(QStringLiteral("seq")).toULongLong() > seq) out.append(event);
    return out;
}

void HealthTab::drainKmsg() {
    // The wake list is shared with the Kernel log page: see kmsgwake.h.
    char buf[8192];
    bool relevant = false;
    for (int i = 0; i < 512; ++i) {  // bounded: a flood must not pin the GUI thread
        const ssize_t n = ::read(kmsgFd_, buf, sizeof buf - 1);
        if (n < 0 && errno == EPIPE) continue;  // record overwritten meanwhile
        if (n <= 0) break;                      // EAGAIN: drained
        if (relevant) continue;
        buf[n] = 0;
        if (kmsgwake::wakes(buf)) relevant = true;
    }
    if (relevant && !debounce_->isActive()) debounce_->start();
}

void HealthTab::scan() {
    perfprobe::HealthSpan scanPerf("health_scan_dispatch");
    if (busy_) {
        if (!needsRoot_) debounce_->start();
        return;
    }
    if (!QFileInfo(helperPath()).isExecutable()) {
        source_->setText(QStringLiteral("tune-helper is not installed."));
        showScanWarning(tr("Kernel event monitoring is unavailable: tune-profile-helper was not found."));
        overview_->setKernelAvailable(false);
        return;
    }
    busy_ = true;
    const QJsonObject req{{QStringLiteral("op"), QStringLiteral("health")}, {QStringLiteral("since"), qint64(savedCaptureSeq_)}};
    if (needsRoot_) {
        // health-reader: read-only, classified events only, silent polkit action at every
        // security level -- this runs at start-up and on a timer with the window hidden.
        privileged::run(privileged::helperPath(QStringLiteral("health-reader")), req, this, [this](const privileged::Result &r) {
            busy_ = false;
            if (!r.reached) {
                source_->setText(tr("Kernel log restricted and pkexec failed: ") + r.message());
                showScanWarning(tr("Kernel monitoring is unavailable: %1").arg(r.message()));
                overview_->setKernelAvailable(false);
                return;
            }
            onReply(r.json, true);
        });
        return;
    }
    auto *p = new QProcess(this);
    consolelog::watch(p, QJsonDocument(req).toJson(QJsonDocument::Compact));
    QPointer<QProcess> guard(p);
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus status) {
        busy_ = false;
        const QByteArray out = p->readAllStandardOutput();
        p->deleteLater();
        const auto reply = userhelper::lastJsonLine(out);
        if (status != QProcess::NormalExit || reply.isEmpty()
            || (code != 0 && reply.value(QStringLiteral("ok")).toBool())) {
            const auto error = tr("Kernel monitor stopped or returned an invalid reply.");
            onReply(QJsonObject{{QStringLiteral("error"), error}}, false);
            return;
        }
        onReply(reply, false);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        busy_ = false;
        showScanWarning(tr("Kernel monitor could not start."));
        overview_->setKernelAvailable(false);
        p->deleteLater();
    });
    QTimer::singleShot(10000, p, [guard] { if (guard && guard->state() != QProcess::NotRunning) guard->kill(); });
    p->start(helperPath(), {});
    p->write(QJsonDocument(req).toJson(QJsonDocument::Compact));
    p->closeWriteChannel();
}

void HealthTab::onReply(const QJsonObject &r, bool viaRoot) {
    perfprobe::HealthSpan replyPerf("health_scan_reply");
    if (!r.value(QStringLiteral("ok")).toBool()) {
        if (r.value(QStringLiteral("needs_root")).toBool() && !needsRoot_) {
            needsRoot_ = true;
            curves_->setKernelLog(false);
            timer_->start(POLL_ROOT_MS);
            QTimer::singleShot(0, this, &HealthTab::scan);
            return;
        }
        monitorstatus::noteHelperFailure(QStringLiteral("health scan"), r.value(QStringLiteral("error")).toString());
        source_->setText(QStringLiteral("Scan failed: ") + r.value(QStringLiteral("error")).toString());
        showScanWarning(tr("Kernel monitoring failed: %1").arg(r.value(QStringLiteral("error")).toString()));
        overview_->setKernelAvailable(false);
        return;
    }
    const auto reject = [this] {
        const auto error = tr("Kernel monitor returned invalid event data.");
        monitorstatus::noteHelperFailure(QStringLiteral("health scan"), QStringLiteral("invalid event data"));
        source_->setText(error);
        showScanWarning(error);
        overview_->setKernelAvailable(false);
    };
    const auto bootId = QString::fromStdString(diagnostichistory::fullBoot(
        r.value(QStringLiteral("boot_id")).toString().toStdString()));
    const auto cursor = r.value(QStringLiteral("last_seq")).toInteger(-1);
    const auto events = r.value(QStringLiteral("events"));
    if (bootId.isEmpty() || (!savedBoot_.isEmpty() && bootId != savedBoot_)
        || cursor < qint64(lastSeq_) || !events.isArray()) {
        reject();
        return;
    }
    auto ev = events.toArray();
    const auto clock = kernelwalltime::Anchor::capture();
    static const QRegularExpression token(QStringLiteral("\\A[A-Za-z0-9_-]+\\z"));
    qint64 previous = qint64(savedCaptureSeq_);
    for (const auto &v : ev) {
        const auto e = v.toObject();
        const auto sequence = e.value(QStringLiteral("seq")).toInteger(-1);
        if (sequence <= previous || sequence > cursor || e.value(QStringLiteral("ts_us")).toInteger(-1) < 0
            || !token.match(e.value(QStringLiteral("level")).toString()).hasMatch()
            || !token.match(e.value(QStringLiteral("kind")).toString()).hasMatch()
            || !e.value(QStringLiteral("title")).isString() || !e.value(QStringLiteral("text")).isString()) {
            reject();
            return;
        }
        previous = sequence;
    }
    for (qsizetype i = 0; i < ev.size(); ++i) {
        auto e = ev.at(i).toObject();
        e.insert(QStringLiteral("wall_ms"), clock ? clock->toWallMs(e.value("ts_us").toInteger(-1)) : 0);
        ev.replace(i, e);
    }
    const bool saved = persist(ev, bootId);
    if (saved) {
        savedCaptureSeq_ = quint64(cursor);
        if (!needsRoot_) timer_->stop();
    } else if (!timer_->isActive()) {
        // Retry on quiet systems even if the kernel produces no new events.
        timer_->start(POLL_ROOT_MS);
    }

    // B3: records the kernel overwrote before they were read are a gap in what was checked.
    const qint64 lost = std::max<qint64>(0, r.value(QStringLiteral("lost")).toInteger(0));
    const bool overrun = r.value(QStringLiteral("overrun")).toBool();
    const bool more = r.value(QStringLiteral("more")).toBool() && saved;
    monitorstatus::noteHelperOk();
    monitorstatus::noteKernelScan(saved, lost, overrun);
    if (!continuingScan_) { scanLost_ = 0; scanOverrun_ = false; }
    scanLost_ += std::min(lost, std::numeric_limits<qint64>::max() - scanLost_);
    scanOverrun_ |= overrun;
    continuingScan_ = more || !saved;
    scanWarning_->setVisible(false);
    source_->setText(viaRoot
        ? tr("Kernel log is restricted (kernel.dmesg_restrict=1): read through pkexec every %1 min. "
                         "sysctl kernel.dmesg_restrict=0 allows direct, faster checks.").arg(POLL_ROOT_MS / 60000)
        : tr("Watching the kernel log directly (scans only when a relevant line appears)."));

    const bool changed = !ev.isEmpty() && ev.last().toObject().value(QStringLiteral("seq")).toInteger() > qint64(lastSeq_);
    snapshotsThisScan_ = 0;
    int newBad = 0;
    bool newCritical = false;
    QString firstBad;
    for (const QJsonValue &v : ev) {
        const QJsonObject e = v.toObject();
        if (e.value(QStringLiteral("seq")).toInteger() <= qint64(lastSeq_)) continue;
        sessionEvents_.append(QVariantMap{{QStringLiteral("seq"), qulonglong(e.value(QStringLiteral("seq")).toInteger())},
            {QStringLiteral("kind"), e.value(QStringLiteral("kind")).toString()},
            {QStringLiteral("level"), e.value(QStringLiteral("level")).toString()},
            {QStringLiteral("title"), e.value(QStringLiteral("title")).toString()},
            {QStringLiteral("boot_id"), bootId}});
        if (sessionEvents_.size() > 5000) sessionEvents_.removeFirst();
        addEvent(e, bootId);
        if (!first_) Q_EMIT fault(e);
        const QString lvl = e.value(QStringLiteral("level")).toString();
        if (lvl == QLatin1String("critical") || lvl == QLatin1String("error")) {
            const bool critical = lvl == QLatin1String("critical");
            if (critical) captureSnapshot(e, bootId);
            // Errors the user marked reviewed are not announced again by the next start.
            const auto when = e.value(QStringLiteral("wall_ms")).toInteger();
            if (first_ && when && when <= seenMs_) continue;
            newCritical |= critical;
            if (!newBad++) firstBad = e.value(QStringLiteral("title")).toString();
        }
    }
    lastSeq_ = quint64(cursor);

    // B2: the start-up history can span several pages; it is summed up once, after the last page.
    if (first_) {
        startupBad_ += newBad;
        startupCritical_ = startupCritical_ || newCritical;
        if (startupFirstBad_.isEmpty()) startupFirstBad_ = firstBad;
        if (more) {
            newBad = 0; // publish coverage and rows now; defer only the startup notification
        } else {
            newBad = std::exchange(startupBad_, 0);
            newCritical = std::exchange(startupCritical_, false);
            firstBad = std::exchange(startupFirstBad_, QString());
        }
    }
    if (newBad) {
        const QString severity = newCritical ? notifyprefs::CRITICAL_LEVEL : notifyprefs::ERROR_LEVEL;
        if (first_) Q_EMIT alert(notifyprefs::KERNEL, severity, tr("Health Center"), tr("%n hardware or driver error(s) since start-up. Open Events & Alerts for details.", nullptr, newBad));
        else if (healthcenter::alertDue(alertState_, QStringLiteral("kernel"), newCritical ? 2 : 1, QDateTime::currentSecsSinceEpoch())) {
            const int earlier = std::exchange(pendingAlerts_, 0);
            const int combinedSeverity = std::max(newCritical ? 2 : 1, std::exchange(pendingSeverity_, 0));
            pendingTimer_->stop();
            alertState_.severity = combinedSeverity;
            QString text = newBad == 1 ? firstBad : tr("%1 new errors: %2").arg(newBad).arg(firstBad);
            if (earlier) text += tr(" (+%1 related in the last minutes)").arg(earlier);
            Q_EMIT alert(notifyprefs::KERNEL, combinedSeverity == 2 ? notifyprefs::CRITICAL_LEVEL : notifyprefs::ERROR_LEVEL, tr("Health Center"), text);
        } else {
            // Summed up: one notification when the quiet window ends.
            pendingAlerts_ += newBad;
            pendingSeverity_ = std::max(pendingSeverity_, newCritical ? 2 : 1);
            if (!pendingTimer_->isActive()) {
                const auto remaining = std::clamp<qint64>(alertState_.lastShown + 300 - QDateTime::currentSecsSinceEpoch(), 1, 300);
                pendingTimer_->start(int(remaining * 1000));
            }
        }
    }
    if (!more) first_ = false;

    QStringList aer;
    for (const QJsonValue &v : r.value(QStringLiteral("aer")).toArray()) {
        const QJsonObject a = v.toObject();
        const QJsonValue corrected = a.value(QStringLiteral("cor"));
        const QJsonValue nf = a.value(QStringLiteral("nonfatal"));
        const QJsonValue fatal = a.value(QStringLiteral("fatal"));
        if (corrected.isDouble() && nf.isDouble() && fatal.isDouble() &&
            corrected.toInteger() == 0 && nf.toInteger() == 0 && fatal.toInteger() == 0) continue;
        const qint64 bad = nf.toInteger() + fatal.toInteger();
        aer << QStringLiteral("<span style='color:%1'>%2 %3: %4 corrected, %5 uncorrectable</span>")
                   .arg(QString::fromLatin1(bad ? theme::DANGER : theme::FG_DIM))
                   .arg(a.value(QStringLiteral("what")).toString())
                   .arg(a.value(QStringLiteral("dev")).toString())
                   .arg(corrected.isDouble() ? QString::number(corrected.toInteger()) : QStringLiteral("Unknown"))
                   .arg(nf.isDouble() && fatal.isDouble() ? QString::number(bad) : QStringLiteral("Unknown"));
    }
    aer_->setText(aer.isEmpty() ? QStringLiteral("<span style='color:%1'>PCIe AER counters: no nonzero totals reported (some devices may be unsupported).</span>").arg(theme::MUTED)
                                : QStringLiteral("PCIe AER counters (since boot):<br>") + aer.join(QStringLiteral("<br>")));
    overview_->setKernelAvailable(saved);
    showScanWarning(saved ? QString() : logInfo_->text());
    updateSummary();
    if (changed) applyDayFilter();
    if (saved && !ev.isEmpty()) {
        refreshDays();
        overview_->scheduleRefresh();
    }
    if (more) QTimer::singleShot(0, this, &HealthTab::scan);
}

void HealthTab::showScanWarning(const QString &error) {
    QString warning = error;
    if (scanLost_ || scanOverrun_) {
        const QString coverage = scanLost_ ? tr("The kernel overwrote %n log record(s) before Centurion could read them; events in that range may be missing.", nullptr, int(std::min<qint64>(scanLost_, INT_MAX)))
                                   : tr("The kernel log buffer overflowed while it was being read; some events may be missing.");
        if (!warning.isEmpty()) warning += QLatin1Char('\n');
        warning += coverage;
    }
    scanWarning_->setText(warning);
    scanWarning_->setVisible(!warning.isEmpty());
}

void HealthTab::flushPendingAlerts() {
    if (!pendingAlerts_) return;
    const int n = std::exchange(pendingAlerts_, 0);
    alertState_.lastShown = QDateTime::currentSecsSinceEpoch();
    alertState_.severity = std::exchange(pendingSeverity_, 0);
    Q_EMIT alert(notifyprefs::KERNEL, alertState_.severity == 2 ? notifyprefs::CRITICAL_LEVEL : notifyprefs::ERROR_LEVEL, tr("Health Center"),
                 tr("%n more related hardware or driver error(s) in the last minutes. Open Events & Alerts for details.", nullptr, n));
}

void HealthTab::captureSnapshot(const QJsonObject &event, const QString &bootId) {
    // Now (the samples before it) and once more two minutes later (the samples after it); the second
    // capture replaces the first. The ring is read on a worker. At most a few per scan.
    if (++snapshotsThisScan_ > 3) return;
    if (sampler_) sampler_->persistNow();  // the pressure minutes before it, too
    const auto capture = [event, bootId] {
        QThreadPool::globalInstance()->start([event, bootId] { healthcenter::captureIncidentSnapshot(event, bootId); });
    };
    capture();
    QTimer::singleShot(130 * 1000, this, capture);
}

void HealthTab::addEvent(const QJsonObject &e, const QString &bootId) {
    const QString kind = e.value(QStringLiteral("kind")).toString();
    const QString rawTitle = e.value(QStringLiteral("title")).toString();
    const int code = e.value(QStringLiteral("code")).toInt();
    const double tsUs = e.value(QStringLiteral("ts_us")).toDouble();
    QString title = rawTitle;
    const auto level = e.value(QStringLiteral("level")).toString();
    if (kind == QLatin1String("xid")) {
        const QString pci = e.value(QStringLiteral("pci")).toString();
        if (code == 154) {
            if (!lastRootXid_.isEmpty() && !pci.isEmpty() && pci == lastRootXidPci_ &&
                bootId == lastRootXidBoot_ && tsUs >= lastRootXidUs_ && tsUs - lastRootXidUs_ <= 300e6)
                title += QStringLiteral("  (preceding same-GPU Xid, NOT proven cause: ") + lastRootXid_ + QLatin1Char(')');
        } else {
            lastRootXid_ = title;
            lastRootXidPci_ = pci;
            lastRootXidBoot_ = bootId;
            lastRootXidUs_ = tsUs;
        }
    }
    const auto eventMs = e.value(QStringLiteral("wall_ms")).toInteger();
    const auto eventTime = eventMs ? QDateTime::fromMSecsSinceEpoch(eventMs) : QDateTime{};
    if (eventMs > seenMs_ || !eventMs) ++unreviewed_;

    // Never combine severities, dates or devices. If there is no PCI identity,
    // retain distinct kernel messages even when the classifier title is generic.
    const auto pci = e.value(QStringLiteral("pci")).toString();
    const auto day = eventTime.date().toString(Qt::ISODate);
    const auto identity = pci.isEmpty() ? e.value(QStringLiteral("text")).toString() : pci;
    const QString key = QString::fromUtf8(QJsonDocument(QJsonArray{bootId, day, kind, code, level, rawTitle, identity})
                                          .toJson(QJsonDocument::Compact));
    auto g = groups_.find(key);
    if (g != groups_.end() && tsUs >= g->lastUs && tsUs - g->lastUs <= GROUP_US) {
        g->lastUs = tsUs;
        ++g->n;
        g->row->setData(0, Qt::UserRole + 6, g->n);
        auto seqs = g->row->data(0, Qt::UserRole + 7).value<QList<quint64>>();
        seqs.append(quint64(e.value(QStringLiteral("seq")).toInteger()));
        if (seqs.size() > MAX_ROWS) seqs.removeFirst();
        g->row->setData(0, Qt::UserRole + 7, QVariant::fromValue(seqs));
        list_->insertTopLevelItem(0, list_->takeTopLevelItem(list_->indexOfTopLevelItem(g->row)));  // newest first
        g->row->setText(0, g->firstTime.toString(QStringLiteral("yyyy-MM-dd HH:mm")) +
                           QStringLiteral(" – ") + eventTime.toString(QStringLiteral("HH:mm")));
        g->row->setText(3, (technicalEvents_->isChecked() ? g->base : friendlyEvent(e)) + tr("  ×%1").arg(g->n));
        return;
    }

    auto *it = new QTreeWidgetItem({eventTime.toString(QStringLiteral("yyyy-MM-dd HH:mm")),
                                    level == QLatin1String("critical") ? tr("Critical") :
                                    level == QLatin1String("error") ? tr("Error") : tr("Notice"),
                                    kind.toUpper(), technicalEvents_->isChecked() ? title : friendlyEvent(e)});
    it->setToolTip(3, tr("Original: %1\nKernel uptime: %2\n%3")
                          .arg(title, uptime(quint64(tsUs)), e.value(QStringLiteral("text")).toString()));
    it->setData(0, Qt::UserRole + 4, level);
    it->setData(0, Qt::UserRole + 5, title);
    // The record itself (with its boot and seq) travels with the row: the menu and double-click need them.
    QJsonObject stored = e;
    stored.insert(QStringLiteral("boot_id"), bootId);
    it->setData(0, Qt::UserRole, QJsonDocument(stored).toJson(QJsonDocument::Compact));
    it->setData(0, Qt::UserRole + 1, key);  // its group, so a row dropped below forgets it
    it->setData(0, Qt::UserRole + 2, eventTime.date().toString(Qt::ISODate));  // its day, for the day chart
    const QColor c(levelColor(e.value(QStringLiteral("level")).toString()));
    for (int i = 0; i < 4; ++i) it->setForeground(i, c);
    glyphs::cell(it, 1, levelGlyph(level));
    glyphs::cell(it, 2, glyphs::eventKind(kind));
    list_->insertTopLevelItem(0, it);  // newest first
    groups_[key] = Group{it, title, eventTime, tsUs, 1};
    while (list_->topLevelItemCount() - historyRows_.size() > MAX_ROWS) {
        int lastLive = list_->topLevelItemCount() - 1;
        while (lastLive >= 0 && list_->topLevelItem(lastLive)->data(0, Qt::UserRole + 3).toBool()) --lastLive;
        if (lastLive < 0) break;
        QTreeWidgetItem *old = list_->takeTopLevelItem(lastLive);
        const QString oldKey = old->data(0, Qt::UserRole + 1).toString();
        if (groups_.value(oldKey).row == old) groups_.remove(oldKey);
        delete old;
    }
}

void HealthTab::markSeen() {
    seenMs_ = QDateTime::currentMSecsSinceEpoch();
    guiSettings().setValue(QStringLiteral("health/seen_ms"), seenMs_);
    unreviewed_ = 0;
    updateSummary();
    overview_->refresh();  // the Overview cards, and the Home badge through them, count the same way
}

void HealthTab::showPage(QWidget *page) {
    perfprobe::HealthSpan pagePerf("health_show_page");
    if (!page || !pages_) return;
    if (toolOf(page)) { openTool(page); return; }
    if (!pageItems_.contains(page)) return;
    QTreeWidgetItem *item = pageItems_.value(page);
    if (item->isHidden() || item->parent()->isHidden()) {
        // Navigation initiated by an overview card must never be blocked by a
        // search filter; clear it before selecting the target.
        if (navSearch_) navSearch_->clear();
        item->setHidden(false);
        item->parent()->setHidden(false);
    }
    item->parent()->setExpanded(true);
    navigation_->setCurrentItem(item);
    pages_->setCurrentWidget(page);
}

void HealthTab::showDiagnostics(int tab) {
    diagnostics_->showTab(static_cast<DiagnosticsPage::Tab>(tab));
    showPage(diagnostics_);
}

void HealthTab::addToolPage(QWidget *page, const QString &label, const QString &key) {
    if (key == QLatin1String("Kernel tuning")) {
        auto *wrapper = new QWidget;
        auto *layout = new QVBoxLayout(wrapper);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(page);
        page = wrapper;
    }
    addTool(page, label, key);
    if (toolResults_) {
        auto *item = new QTreeWidgetItem(toolResults_, {label});
        item->setData(0, Qt::UserRole, QStringLiteral("tool:") + key);
        item->setToolTip(0, toolDescription(page, key));
        glyphs::cell(item, 0, toolGlyph(key));
        item->setHidden(true);
    }
    rebuildToolCatalog();
    if (QTreeWidgetItem *current = navigation_->currentItem())  // the open page may link to this tool
        updateRelated(current->data(0, Qt::UserRole).toString());
}

void HealthTab::refreshCoSearchLock() {
    const bool searching = privileged::coSearchActive();
    for (const auto &key : {QStringLiteral("cooling"), QStringLiteral("backup"), QStringLiteral("testing")})
        if (auto *page = pageByKey(key)) page->setEnabled(!searching);
    for (const auto &key : {QStringLiteral("CPU"), QStringLiteral("Kernel tuning"), QStringLiteral("Firmware updates")})
        if (const auto *tool = toolByKey(key)) tool->page->setEnabled(!searching);
    updateCoSearchNotice();
}

void HealthTab::updateCoSearchNotice() {
    QWidget *page = pages_->currentWidget();
    if (page == toolDirectory_ && toolMode_->currentIndex() == 1) page = toolPages_->currentWidget();
    coSearchNotice_->setVisible(privileged::coSearchActive() && page && !page->isEnabled());
}

// ── System tools ───────────────────────────────────────────────────────────────

void HealthTab::addTool(QWidget *page, const QString &label, const QString &key) {
    tools_ << Tool{page, key, label};
    toolPages_->addWidget(page);
}

const HealthTab::Tool *HealthTab::toolOf(QWidget *page) const {
    for (const Tool &t : tools_)
        if (t.page == page) return &t;
    return nullptr;
}

const HealthTab::Tool *HealthTab::toolByKey(const QString &key) const {
    for (const Tool &t : tools_)
        if (t.key == key) return &t;
    return nullptr;
}

QStringList HealthTab::toolList(const QString &setting) const {
    QStringList keys;
    for (const QString &k : guiSettings().value(setting).toStringList())
        if (toolByKey(k)) keys << k;  // a tool this system no longer has is skipped, not shown as a dead button
    return keys;
}

void HealthTab::openTool(QWidget *page) {
    perfprobe::HealthSpan toolPerf("health_open_tool");
    const Tool *t = toolOf(page);
    if (!t) return;
    const toolcatalog::Info info = toolcatalog::tool(t->key);
    toolPath_->setText(tr("System Tools › %1 › %2").arg(toolcatalog::areaName(info.area), t->label));
    toolBadges_->setText(toolcatalog::badges(info.flags).join(QStringLiteral(" · ")));
    if (toolTile_) {
        toolTile_->setGlyph(toolGlyph(t->key));
        toolName_->setText(t->label);
        toolPath_->setText(tr("System Tools › %1 › %2").arg(toolcatalog::areaName(info.area), QString()).section(QStringLiteral(" › "), 0, 1));
        toolBadges_->setVisible(!toolBadges_->text().isEmpty());
    }
    const bool pinned = guiSettings().value(QStringLiteral("health/pinned_tools")).toStringList().contains(t->key);
    toolPin_->setChecked(pinned);
    toolPin_->setText(pinned ? tr("★ In Favorites") : tr("☆ Add to Favorites"));
    toolPages_->setCurrentWidget(page);  // a LazyWidget builds (and its tool runs) only now
    toolMode_->setCurrentIndex(1);
    QStringList recent = guiSettings().value(QStringLiteral("health/recent_tools")).toStringList();
    recent.removeAll(t->key);
    recent.prepend(t->key);
    guiSettings().setValue(QStringLiteral("health/recent_tools"), QStringList(recent.mid(0, 6)));
    const QString target = QStringLiteral("tool:") + t->key;
    {
        const bool was = replaying_;
        replaying_ = true;  // the rail's own "page:tools" step is part of this one
        showPage(toolDirectory_);
        replaying_ = was;
    }
    record(target);
    rebuildToolCatalog();
}

void HealthTab::showToolCatalog() {
    const bool alreadyVisible = toolScroll_->isVisible();
    toolMode_->setCurrentIndex(0);
    if (alreadyVisible) rebuildToolCatalog();
    record(QStringLiteral("page:tools"));
}

void HealthTab::togglePin() {
    const Tool *t = toolOf(toolPages_->currentWidget());
    if (!t) return;
    QStringList pinned = guiSettings().value(QStringLiteral("health/pinned_tools")).toStringList();
    if (pinned.contains(t->key)) pinned.removeAll(t->key);
    else pinned << t->key;
    guiSettings().setValue(QStringLiteral("health/pinned_tools"), pinned);
    toolPin_->setChecked(pinned.contains(t->key));
    toolPin_->setText(pinned.contains(t->key) ? tr("★ In Favorites") : tr("☆ Add to Favorites"));
    rebuildToolCatalog();
}

// The directory deliberately presents information before actions. One whole card opens the
// existing page; its star is a separate, keyboard-focusable action and never opens that tool.
QWidget *HealthTab::toolButton(const Tool &t, bool featured, bool pinned) {
    const toolcatalog::Info info = toolcatalog::tool(t.key);
    // A content-sized clickable frame keeps the entire explanation visible and
    // leaves the separate star control independently focusable/clickable.
    auto *card = new DiagnosticEntryCard;
    card->setObjectName(featured ? QStringLiteral("healthFeaturedTool") : QStringLiteral("healthCatalogTool"));
    card->setAccessibleName(tr("Open %1").arg(t.label));
    card->setToolTip(toolDescription(t.page, t.key));
    card->setCursor(Qt::PointingHandCursor);
    card->setFocusPolicy(Qt::StrongFocus);
    if (!theme::experimentalEnabled()) theme::setLiveSheet(card, [card] { return QStringLiteral("QFrame#%1{background:%2;border:1px solid %3;border-radius:10px;}"
                                       "QFrame#%1:hover,QFrame#%1:focus{border-color:%4;}"
                                       "QFrame#%1 QLabel{background:transparent;border:0;}")
                        .arg(card->objectName(), theme::BG2, theme::BORDER, theme::ACCENT_SOFT); });
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    QWidget *page = t.page;
    card->setActivation([this, page] { openTool(page); });

    auto *row = new QHBoxLayout(card);
    row->setContentsMargins(featured ? 12 : 10, featured ? 11 : 9, 9, featured ? 11 : 9);
    row->setSpacing(7);
    if (theme::experimentalEnabled()) row->addWidget(new glyphs::Tile(toolGlyph(t.key), 32), 0, Qt::AlignTop);
    auto *textArea = new QWidget;
    textArea->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    // No inner button: let the frame receive a click anywhere on the card body.
    textArea->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *contents = new QVBoxLayout(textArea);
    contents->setContentsMargins(0, 0, 0, 0);
    contents->setSpacing(5);
    auto *title = new QLabel(t.label);
    title->setTextFormat(Qt::PlainText);
    title->setWordWrap(true);
    theme::setLiveSheet(title, [] { return QStringLiteral("color:%1;font-weight:700;").arg(theme::FG); });
    contents->addWidget(title);
    const QString about = t.page->property("toolAbout").toString().simplified();
    if (!about.isEmpty()) {
        auto *description = new QLabel(about);
        description->setWordWrap(true);
        description->setTextFormat(Qt::PlainText);
        theme::setLiveSheet(description, [] { return QStringLiteral("color:%1;font-size:8pt;").arg(theme::FG_DIM); });
        contents->addWidget(description);  // no line/height cap: never cut off text
    }
    QStringList notes = toolcatalog::badges(info.flags);
    const bool passive = info.flags == 0;
    if (passive) notes << tr("Read-only");
    auto *badge = new QLabel(notes.join(QStringLiteral("  ·  ")));
    badge->setTextFormat(Qt::PlainText);
    badge->setWordWrap(true);
    theme::setLiveSheet(badge, [passive] { return QStringLiteral("color:%1;font-size:8pt;")
                         .arg(passive ? theme::FG_DIM : theme::WARN); });
    contents->addWidget(badge);
    row->addWidget(textArea, 1);

    auto *pin = new QToolButton;
    pin->setObjectName(QStringLiteral("healthCatalogPin"));
    pin->setText(pinned ? QStringLiteral("★") : QStringLiteral("☆"));
    pin->setToolTip(pinned ? tr("Remove from favorites") : tr("Add to favorites"));
    pin->setAccessibleName(pin->toolTip() + QStringLiteral(": ") + t.label);
    pin->setCursor(Qt::PointingHandCursor);
    theme::setLiveSheet(pin, [pinned] { return QStringLiteral("QToolButton#healthCatalogPin{background:transparent;border:none;color:%1;"
                                      "font-size:15pt;padding:4px;}"
                                      "QToolButton#healthCatalogPin:hover{color:%2;}")
                       .arg(pinned ? theme::ACCENT : theme::FG_DIM, theme::ACCENT); });
    connect(pin, &QToolButton::clicked, this, [this, key = t.key] {
        QStringList pinned = guiSettings().value(QStringLiteral("health/pinned_tools")).toStringList();
        if (pinned.contains(key)) pinned.removeAll(key);
        else pinned << key;
        guiSettings().setValue(QStringLiteral("health/pinned_tools"), pinned);
        rebuildToolCatalog();
    });
    row->addWidget(pin, 0, Qt::AlignTop);
    return card;
}

void HealthTab::rebuildToolCatalog() {
    if (!toolScroll_ || !toolSearch_) return;
    if (catalogTimer_) catalogTimer_->stop();
    // Build cards only for visible groups. Hidden (another page, a
    // tool, the window in the tray), the catalog is marked stale and built when it is shown (eventFilter).
    if (!toolScroll_->isVisible()) return;
    perfprobe::HealthSpan catalogPerf("health_catalog_rebuild");
    const QString query = toolSearch_->text().trimmed();
    const bool browsing = query.isEmpty() && toolAreaFilter_ < 0 && toolFilter_ == QLatin1String("all");
    const QStringList collapsed = collapsedToolGroups();
    groupsButton_->setText(collapsed.isEmpty() ? tr("Collapse All") : tr("Expand All"));
    groupsButton_->setVisible(browsing);
    resetTools_->setVisible(!browsing);
    const int width = std::max(toolScroll_->viewport()->width(), 300);
    // Keep room for the tool descriptions and warning badges.
    toolColumns_ = std::clamp(width / 480, 1, 2);
    toolFeaturedColumns_ = std::clamp(width / 390, 1, 3);
    const QString terms = toolcatalog::explainTerms(query);
    toolTerms_->setText(terms);
    toolTerms_->setVisible(!terms.isEmpty());

    auto *catalog = new QWidget;
    catalog->setObjectName(QStringLiteral("healthToolCatalog"));
    auto *v = new QVBoxLayout(catalog);
    v->setContentsMargins(0, 3, 6, 7);
    v->setSpacing(13);

    auto heading = [](const QString &text, const QString &hint) -> QWidget * {
        auto *w = new QWidget;
        auto *layout = new QHBoxLayout(w);
        layout->setContentsMargins(0, 5, 0, 1);
        layout->setSpacing(10);
        auto *title = new QLabel(text);
        QFont f = title->font();
        f.setBold(true);
        f.setPointSize(f.pointSize() + 2);
        title->setFont(f);
        layout->addWidget(title);
        auto *note = new QLabel(hint);
        note->setWordWrap(true);
        theme::setLiveSheet(note, [] { return QStringLiteral("color:%1;font-size:8pt;").arg(theme::FG_DIM); });
        layout->addWidget(note, 1);
        return w;
    };
    const auto pins = toolList(QStringLiteral("health/pinned_tools"));
    const auto recent = toolList(QStringLiteral("health/recent_tools"));
    auto cardsGrid = [this, &pins](const QList<const Tool *> &list, int columns, bool featured) -> QWidget * {
        auto *container = new QWidget;
        auto *g = new QGridLayout(container);
        g->setContentsMargins(0, 0, 0, 0);
        g->setSpacing(7);
        for (int c = 0; c < columns; ++c) g->setColumnStretch(c, 1);
        for (int i = 0; i < list.size(); ++i)
            g->addWidget(toolButton(*list[i], featured, pins.contains(list[i]->key)), i / columns, i % columns);
        return container;
    };
    auto byKeys = [this](const QStringList &keys) {
        QList<const Tool *> result;
        QSet<QString> seen;
        for (const QString &k : keys) {
            if (seen.contains(k)) continue;
            if (const Tool *t = toolByKey(k)) { result << t; seen.insert(k); }
        }
        return result;
    };
    // Names only, one click each: a category's tools are in sight before it is opened, and the last ones used.
    auto chips = [this](const QList<const Tool *> &list) -> QWidget * {
        auto *host = new QWidget;
        auto *row = new pageparts::WrapRow(host);
        row->setLeading(true);
        row->setContentsMargins(4, 0, 4, 0);
        row->setSpacing(6);
        for (const Tool *t : list) {
            auto *chip = new QPushButton(QString(t->label).replace(QLatin1Char('&'), QStringLiteral("&&")));
            chip->setObjectName(QStringLiteral("healthToolChip"));
            chip->setProperty("toolKey", t->key);
            glyphs::button(chip, toolGlyph(t->key).toLatin1().constData());
            chip->setToolTip(toolDescription(t->page, t->key));
            chip->setAccessibleName(tr("Open %1").arg(t->label));
            chip->setCursor(Qt::PointingHandCursor);
            connect(chip, &QPushButton::clicked, this, [this, page = t->page] { openTool(page); });
            row->addWidget(chip);
        }
        row->addStretch(1);
        return host;
    };
    auto matchesFilter = [this, &query, &pins, &recent](const Tool &t) {
        const toolcatalog::Info info = toolcatalog::tool(t.key);
        if (toolAreaFilter_ >= 0 && int(info.area) != toolAreaFilter_) return false;
        if (toolFilter_ == QLatin1String("safe") && info.flags != 0) return false;
        if (toolFilter_ == QLatin1String("changes") && !(info.flags & toolcatalog::ChangesSettings)) return false;
        if (toolFilter_ == QLatin1String("recent") && !recent.contains(t.key)) return false;
        if (toolFilter_ == QLatin1String("pinned") && !pins.contains(t.key)) return false;
        return toolcatalog::matches(query, t.label + QLatin1Char('|') + toolcatalog::areaName(info.area) +
                                   QLatin1Char('|') + t.key, info.keywords);
    };

    if (browsing) {
        const auto favorites = byKeys(pins);
        if (!favorites.isEmpty()) {
            v->addWidget(heading(tr("Favorites"), tr("Only tools you have added to favorites are shown here.")));
            v->addWidget(cardsGrid(favorites, std::min(toolFeaturedColumns_, int(favorites.size())), true));
        }
        QList<const Tool *> last;
        for (const Tool *t : byKeys(recent)) if (!pins.contains(t->key)) last << t;
        if (!last.isEmpty()) {
            v->addWidget(heading(tr("Recently used"), tr("The tools you opened last, newest first.")));
            v->addWidget(chips(last));
        }
    }

    // Cross-links are useful for free search, but must not leak into a filtered tool list.
    bool hasPages = false;
    if (!query.isEmpty() && toolAreaFilter_ < 0 && toolFilter_ == QLatin1String("all")) {
        auto *links = new QGridLayout;
        int count = 0;
        for (const auto &entry : navigationEntries()) {
            if (!entry.target.startsWith(QLatin1String("page:")) || entry.target == QStringLiteral("page:tools")
                || !toolcatalog::matches(query, entry.label, entry.keywords)) continue;
            auto *b = new QPushButton(QString(entry.label).replace(QLatin1Char('&'), QStringLiteral("&&")));
            glyphs::button(b, pageGlyph(entry.target.mid(5)).toLatin1().constData());
            b->setCursor(Qt::PointingHandCursor);
            connect(b, &QPushButton::clicked, this, [this, target = entry.target] { followNavigationTarget(target); });
            links->addWidget(b, count / toolFeaturedColumns_, count % toolFeaturedColumns_);
            ++count;
        }
        hasPages = count > 0;
        if (hasPages) {
            v->addWidget(heading(tr("Health Pages"), tr("Pages of the Health Center that match the search.")));
            v->addLayout(links);
        } else delete links;
    }

    int shown = 0;
    // Recent: the tools in the order they were opened, newest first, instead of by area.
    const bool recentOrder = toolFilter_ == QLatin1String("recent");
    if (recentOrder) {
        QList<const Tool *> list;
        for (const Tool *t : byKeys(recent))
            if (matchesFilter(*t)) list << t;
        if (!list.isEmpty()) {
            shown = int(list.size());
            v->addWidget(heading(tr("Recently used"), tr("The tools you opened last, newest first.")));
            v->addWidget(cardsGrid(list, toolColumns_, false));
        }
    }
    // The closed categories' names share one width, so that their tools line up. Beside the name: arrow, picture, padding.
    QFont categoryFont = font();
    categoryFont.setBold(true);
    int categoryWidth = 0;
    for (const auto area : toolcatalog::areas())
        categoryWidth = std::max(categoryWidth, QFontMetrics(categoryFont).horizontalAdvance(toolcatalog::areaName(area)) + 90);
    for (const toolcatalog::Area area : toolcatalog::areas()) {
        if (recentOrder) break;
        QList<const Tool *> list;
        for (const Tool &t : std::as_const(tools_))
            if (toolcatalog::tool(t.key).area == area && matchesFilter(t)) list << &t;
        if (list.isEmpty()) continue;
        shown += list.size();
        const QString title = toolcatalog::areaName(area);
        const QString areaId = QString::number(static_cast<int>(area));
        const bool expanded = !browsing || !collapsed.contains(areaId);
        auto *section = new QFrame;
        section->setObjectName(QStringLiteral("healthCatalogSection"));
        if (!theme::experimentalEnabled()) theme::setLiveSheet(section, [] { return QStringLiteral("QFrame#healthCatalogSection{background:%1;border:1px solid %2;"
                                            "border-radius:10px;}QFrame#healthCatalogSection QLabel{border:none;background:transparent;}")
                               .arg(theme::BG1, theme::BORDER); });
        auto *sectionLayout = new QVBoxLayout(section);
        sectionLayout->setContentsMargins(7, 6, 7, expanded ? 8 : 6);
        sectionLayout->setSpacing(7);
        auto *groupRow = new QWidget;
        auto *groupLayout = new QHBoxLayout(groupRow);
        groupLayout->setContentsMargins(0, 0, 6, 0);
        groupLayout->setSpacing(6);
        const QString caption = QString(title).replace(QLatin1Char('&'), QStringLiteral("&&"));
        auto *group = new QPushButton(QStringLiteral("%1   %2")
                                      .arg(expanded ? QStringLiteral("▾") : QStringLiteral("▸"), caption));
        group->setObjectName(QStringLiteral("healthToolCategory"));
        if (theme::experimentalEnabled()) {
            group->setIcon(glyphs::icon(areaGlyph(area), glyphs::Engine::Tile));
            group->setIconSize({24, 24});
        }
        group->setAccessibleName(tr("%1 category, %2 tools, %3")
                                  .arg(title).arg(list.size()).arg(expanded ? tr("expanded") : tr("collapsed")));
        group->setCursor(Qt::PointingHandCursor);
        // Matching groups remain open for search/category filters; make this explicit instead
        // of presenting a collapse button that appears to do nothing.
        if (!browsing) {
            group->setText(caption);
            group->setFocusPolicy(Qt::NoFocus);
            group->setAttribute(Qt::WA_TransparentForMouseEvents);
            group->setCursor(Qt::ArrowCursor);
        }
        theme::setLiveSheet(group, [] { return QStringLiteral("QPushButton#healthToolCategory{border:0;background:transparent;"
                                            "font-weight:700;text-align:left;padding:5px 7px;}"
                                            "QPushButton#healthToolCategory:hover{color:%1;}").arg(theme::ACCENT); });
        // With the room for it a closed category is one line: its name, its tools, their number.
        const bool inlineChips = !expanded && width >= 900;
        if (inlineChips) group->setFixedWidth(categoryWidth);
        groupLayout->addWidget(group, inlineChips ? 0 : 1);
        if (inlineChips) groupLayout->addWidget(chips(list), 1);
        auto *itemCount = new QLabel(list.size() == 1 ? tr("1 tool") : tr("%1 tools").arg(list.size()));
        theme::setLiveSheet(itemCount, [] { return QStringLiteral("color:%1;font-size:8pt;").arg(theme::FG_DIM); });
        groupLayout->addWidget(itemCount);
        if (browsing) connect(group, &QPushButton::clicked, this, [this, areaId] {
            QStringList &hidden = collapsedToolGroups();
            if (hidden.contains(areaId)) hidden.removeAll(areaId);
            else hidden << areaId;
            rebuildToolCatalog();
        });
        sectionLayout->addWidget(groupRow);
        if (expanded) sectionLayout->addWidget(cardsGrid(list, toolColumns_, false));
        else if (!inlineChips) sectionLayout->addWidget(chips(list));
        v->addWidget(section);
    }
    if (!shown && !hasPages) {
        auto *none = new QLabel;
        if (query.isEmpty() && toolAreaFilter_ < 0 && toolFilter_ == QLatin1String("pinned"))
            none->setText(tr("Select the star beside a tool to add it to Favorites."));
        else if (query.isEmpty() && toolAreaFilter_ < 0 && toolFilter_ == QLatin1String("recent"))
            none->setText(tr("Tools you open will appear here."));
        else none->setText(tr("No tool matches the current search or filter. Try a device, symptom or error code, or clear the filters."));
        none->setWordWrap(true);
        theme::setLiveSheet(none, [] { return QStringLiteral("color:%1;padding:12px;").arg(theme::FG_DIM); });
        v->addWidget(none);
    }
    v->addStretch();
    // Keep the scroll position while starring a tool or expanding one group.
    const int scrollPos = toolScroll_->verticalScrollBar()->value();
    QWidget *old = toolScroll_->takeWidget();
    toolScroll_->setWidget(catalog);
    toolCatalog_ = catalog;
    // A click can originate inside the old catalog. Destroy it only after the
    // currently executing signal handler returns (prevents a use-after-free).
    if (old) old->deleteLater();
    toolScroll_->verticalScrollBar()->setValue(scrollPos);
}

bool HealthTab::eventFilter(QObject *watched, QEvent *event) {
    if (watched == navSearch_ && event->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Down) {
        if (auto *item = firstMatch()) {
            navigation_->setFocus(Qt::TabFocusReason);
            navigation_->setCurrentItem(item);
        }
        return true;
    }
    if (watched == navigation_ && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent *>(event)->key();
        auto *item = navigation_->currentItem();
        if (item && (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space)) {
            if (!item->parent()) { toggleGroup(item); return true; }
            if (item->parent() == toolResults_) {
                followNavigationTarget(item->data(0, Qt::UserRole).toString());
                return true;
            }
        }
    }
    if (toolScroll_ && watched == toolScroll_->viewport() && event->type() == QEvent::Resize &&
        (std::clamp(std::max(toolScroll_->viewport()->width(), 300) / 480, 1, 2) != toolColumns_ ||
         std::clamp(std::max(toolScroll_->viewport()->width(), 300) / 390, 1, 3) != toolFeaturedColumns_))
        if (catalogTimer_) catalogTimer_->start(60);
    return QWidget::eventFilter(watched, event);
}

// ── Navigation: search, targets, history ───────────────────────────────────────

void HealthTab::filterNavigation(const QString &query) {
    const bool searching = !query.trimmed().isEmpty();
    for (int i = 0; i < navigation_->topLevelItemCount(); ++i) {
        auto *group = navigation_->topLevelItem(i);
        if (group == toolResults_) continue;
        int visible = 0;
        for (int n = 0; n < group->childCount(); ++n) {
            auto *item = group->child(n);
            const bool match = toolcatalog::matches(query, item->text(0) + QLatin1Char('|') + group->text(0),
                                                    toolcatalog::pageKeywords(item->data(0, Qt::UserRole).toString()));
            item->setHidden(!match);
            if (match) ++visible;
        }
        group->setHidden(!visible);
        const QVariant saved = group->data(0, Qt::UserRole + 2);
        if (searching) {
            if (!saved.isValid()) group->setData(0, Qt::UserRole + 2, group->isExpanded());
            group->setExpanded(true);
        } else if (saved.isValid()) {
            const auto *current = pageItems_.value(pages_->currentWidget());
            group->setExpanded(saved.toBool() || (current && group == current->parent()));
            group->setData(0, Qt::UserRole + 2, QVariant());
        }
    }
    int tools = 0;
    for (int n = 0; n < toolResults_->childCount(); ++n) {
        auto *item = toolResults_->child(n);
        const QString target = item->data(0, Qt::UserRole).toString();
        const QString key = target.mid(5);
        if (target.startsWith(QLatin1String("page:"))) {
            const bool match = searching && toolcatalog::matches(query, targetLabel(target), toolcatalog::pageKeywords(key));
            item->setHidden(!match);
            if (match) ++tools;
            continue;
        }
        const toolcatalog::Info info = toolcatalog::tool(key);
        const bool match = !query.trimmed().isEmpty() &&
                           toolcatalog::matches(query, item->text(0) + QLatin1Char('|') + toolcatalog::areaName(info.area) + QLatin1Char('|') + key, info.keywords);
        item->setHidden(!match);
        if (match) ++tools;
    }
    toolResults_->setHidden(!tools);
    toolResults_->setExpanded(true);
    noMatch_->setVisible(searching && !firstMatch());
}

QTreeWidgetItem *HealthTab::firstMatch() const {
    for (int i = 0; i < navigation_->topLevelItemCount(); ++i) {
        const auto *group = navigation_->topLevelItem(i);
        if (group->isHidden()) continue;
        for (int n = 0; n < group->childCount(); ++n)
            if (!group->child(n)->isHidden()) return group->child(n);
    }
    return nullptr;
}

void HealthTab::openBestMatch() {
    const QString query = navSearch_->text().trimmed();
    if (query.isEmpty()) return;
    QString target;
    int best = -1;
    for (int i = 0; i < navigation_->topLevelItemCount(); ++i) {
        const auto *group = navigation_->topLevelItem(i);
        if (group->isHidden()) continue;
        for (int n = 0; n < group->childCount(); ++n) {
            const auto *item = group->child(n);
            if (item->isHidden()) continue;
            QString where = item->data(0, Qt::UserRole).toString();
            const bool page = !where.startsWith(QLatin1String("tool:"));
            if (page && !where.startsWith(QLatin1String("page:"))) where.prepend(QStringLiteral("page:"));
            const QString key = where.mid(5);
            // A name beats a search word, whichever comes first in the list.
            const int score = std::max(0, toolcatalog::navigationScore(query, targetLabel(where), page ? toolcatalog::pageKeywords(key) : toolcatalog::tool(key).keywords));
            // System Information names every part of the computer; a part's own page answers better.
            const int rank = 2 * score + (key == QLatin1String("sysinfo") ? 0 : 1);
            if (rank > best) { best = rank; target = where; }
        }
    }
    if (!target.isEmpty()) followNavigationTarget(target);
}

void HealthTab::toggleGroup(QTreeWidgetItem *group) {
    group->setExpanded(!group->isExpanded());
    if (!navSearch_->text().trimmed().isEmpty()) return;  // while searching, folding is not a choice to keep
    QStringList folded;
    for (int i = 0; i < navigation_->topLevelItemCount(); ++i) {
        const auto *g = navigation_->topLevelItem(i);
        if (g != toolResults_ && !g->isExpanded()) folded << g->data(0, GROUP_ID).toString();
    }
    guiSettings().setValue(QStringLiteral("health/nav_folded"), folded);
}

QList<HealthTab::NavigationEntry> HealthTab::navigationEntries() const {
    QList<NavigationEntry> entries;
    for (auto it = pageItems_.cbegin(); it != pageItems_.cend(); ++it) {
        const QString key = it.value()->data(0, Qt::UserRole).toString();
        if (!key.isEmpty()) entries.append({QStringLiteral("page:") + key, it.value()->data(0, PAGE_NAME).toString(), toolcatalog::pageKeywords(key)});
    }
    for (int i = 0; i < toolResults_->childCount(); ++i) {
        const QString target = toolResults_->child(i)->data(0, Qt::UserRole).toString();
        if (target.startsWith(QLatin1String("page:")))
            entries.append({target, targetLabel(target), toolcatalog::pageKeywords(target.mid(5))});
    }
    for (const Tool &t : tools_) {
        const auto info = toolcatalog::tool(t.key);
        entries.append({QStringLiteral("tool:") + t.key, t.label, info.keywords + QStringList{t.key, toolcatalog::areaName(info.area)}});
    }
    std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
        const int cmp = QString::localeAwareCompare(a.label, b.label);
        return cmp == 0 ? a.target < b.target : cmp < 0;
    });
    return entries;
}

QWidget *HealthTab::pageByKey(const QString &key) const {
    if (DiagnosticsPage::tabForKey(key) >= 0) return diagnostics_;
    for (auto it = pageItems_.cbegin(); it != pageItems_.cend(); ++it)
        if (it.value()->data(0, Qt::UserRole).toString() == key) return it.key();
    return nullptr;
}

QString HealthTab::targetLabel(const QString &target) const {
    if (target.startsWith(QLatin1String("tool:"))) {
        const Tool *t = toolByKey(target.mid(5));
        return t ? t->label : QString();
    }
    if (target.startsWith(QLatin1String("page:"))) {
        if (const int tab = DiagnosticsPage::tabForKey(target.mid(5)); tab >= 0)
            return pageItems_.value(diagnostics_)->data(0, PAGE_NAME).toString() + QStringLiteral(" › ") + diagnostics_->tabTitle(tab);
        QWidget *page = pageByKey(target.mid(5));
        return page ? pageItems_.value(page)->data(0, PAGE_NAME).toString() : QString();
    }
    return {};
}

void HealthTab::followNavigationTarget(const QString &target) {
    if (!navigateTo(target)) uinavigator::showUnavailable(this);
}

void HealthTab::openGpuCoreTest() {
    if (navigateTo(QStringLiteral("page:curves"))) curves_->showGpuCoreTest();
}

bool HealthTab::navigateTo(const QString &target) {
    if (target.startsWith(QLatin1String("tool:"))) {
        const Tool *t = toolByKey(target.mid(5));
        if (!t) return false;
        if (navSearch_ && !navSearch_->text().isEmpty()) navSearch_->clear();
        openTool(t->page);
        return true;
    }
    if (target.startsWith(QLatin1String("page:"))) {
        QWidget *page = pageByKey(target.mid(5));
        if (!page) return false;
        if (navSearch_ && !navSearch_->text().isEmpty()) navSearch_->clear();
        if (const int tab = DiagnosticsPage::tabForKey(target.mid(5)); tab >= 0)
            diagnostics_->showTab(static_cast<DiagnosticsPage::Tab>(tab));
        if (page == toolDirectory_ && toolMode_->currentIndex() != 0) {
            const bool was = replaying_;
            replaying_ = true;
            toolMode_->setCurrentIndex(0);
            replaying_ = was;
            record(target);
        }
        showPage(page);
        return true;
    }
    return false;
}

void HealthTab::record(const QString &target) {
    if (!replaying_ && (historyPos_ < 0 || history_.value(historyPos_) != target)) {
        history_ = history_.mid(0, historyPos_ + 1);
        history_ << target;
        if (history_.size() > 50) history_.removeFirst();
        historyPos_ = int(history_.size()) - 1;
    }
    if (back_) back_->setEnabled(historyPos_ > 0);
    if (forward_) forward_->setEnabled(historyPos_ + 1 < history_.size());
}

void HealthTab::stepHistory(int delta) {
    const int pos = historyPos_ + delta;
    if (pos < 0 || pos >= history_.size()) return;
    // Skip stale links without moving the cursor away from the displayed page.
    for (int i = pos; i >= 0 && i < history_.size(); i += delta) {
        replaying_ = true;
        const bool opened = navigateTo(history_.at(i));
        replaying_ = false;
        if (!opened) continue;
        historyPos_ = i;
        record(history_.at(i));
        return;
    }
    uinavigator::showUnavailable(this);
}

void HealthTab::openDgpuPage() { showPage(pageByKey(QStringLiteral("dgpu"))); }

void HealthTab::refreshDays() {
    if (!chartRead_.request()) return;
    userhelper::run(QJsonObject{{QStringLiteral("op"), QStringLiteral("event_days")}}, this, [this](const QJsonObject &r) {
        if (chartRead_.finish() == health::Refresh::Result::Restart) { refreshDays(); return; }
        QVector<DayBars::Day> days;
        for (const QJsonValue &v : r.value(QStringLiteral("days")).toArray()) {
            const QJsonObject o = v.toObject();
            DayBars::Day d{o.value(QStringLiteral("d")).toString(), {}};
            const QJsonObject kinds = o.value(QStringLiteral("kinds")).toObject();
            for (auto it = kinds.constBegin(); it != kinds.constEnd(); ++it) d.kinds.insert(it.key(), it.value().toInt());
            days << d;
        }
        days_->setVisible(!days.isEmpty());
        days_->setDays(days);
    });
}

void HealthTab::filterDay(const QString &date) {
    dayFilter_ = dayFilter_ == date ? QString() : date;
    days_->setSelected(dayFilter_);
    loadHistoryDay();
    applyDayFilter();
}

void HealthTab::loadHistoryDay() {
    for (auto *row : std::as_const(historyRows_)) delete row;
    historyRows_.clear();
    dayHistoryLimited_ = false;
    if (!historyRead_.request(!dayFilter_.isEmpty())) return;
    const QPointer<HealthTab> self(this);
    QThreadPool::globalInstance()->start([self, day = dayFilter_] {
        auto tail = diagsrc::savedLog(diagsrc::SavedLog::Health, MAX_ROWS, LOG_MAX_BYTES, day);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, tail = std::move(tail)] {
            if (!self) return;
            const auto result = self->historyRead_.finish();
            if (result == health::Refresh::Result::Restart) self->loadHistoryDay();
            else if (result == health::Refresh::Result::Publish) self->populateHistory(tail);
            self->applyDayFilter();
        }, Qt::QueuedConnection);
    });
}

void HealthTab::populateHistory(const diagsrc::LogTail &tail) {
    // health.log is bounded and rotated; a selected historical day may have
    // fallen out of retention. Never claim that an absent row means no event.
    QSet<QString> seen;
    for (int i = 0; i < list_->topLevelItemCount(); ++i) {
        const auto *item = list_->topLevelItem(i);
        if (item->data(0, Qt::UserRole + 2).toString() != dayFilter_) continue;
        const auto event = QJsonDocument::fromJson(item->data(0, Qt::UserRole).toByteArray()).object();
        const auto boot = event.value(QStringLiteral("boot_id")).toString().toLower();
        const auto seq = event.value(QStringLiteral("seq")).toInteger(-1);
        if (seq < 0 || diagnostichistory::fullBoot(boot.toStdString()).empty()) continue;
        const auto prefix = boot + QLatin1Char('/');
        seen.insert(prefix + QString::number(seq));
        const auto repeats = item->data(0, Qt::UserRole + 7).value<QList<quint64>>();
        for (auto repeat : repeats) seen.insert(prefix + QString::number(repeat));
    }
    dayHistoryLimited_ = tail.omittedLines > 0 || std::any_of(tail.files.cbegin(), tail.files.cend(), [](const auto &file) {
        return file.omittedBytes > 0 || file.rejectedLines > 0 || file.incompleteTail
            || file.state == diagsrc::LogFileState::Unreadable;
    });
    for (auto it = tail.lines.crbegin(); it != tail.lines.crend(); ++it) {
        const auto recordedAt = QDateTime::fromString(it->time, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (!recordedAt.isValid()) { dayHistoryLimited_ = true; continue; }
        if (!diagnostichistory::fullBoot(it->boot.toStdString()).empty()) {
            const auto key = it->key();
            if (seen.contains(key)) continue;
            seen.insert(key);
        }
        const auto &level = it->level;
        const auto &original = it->title;
        const auto &raw = it->text;
        QJsonObject e{{QStringLiteral("kind"), it->kind}, {QStringLiteral("title"), original},
                            {QStringLiteral("level"), level}, {QStringLiteral("text"), raw},
                            {QStringLiteral("boot_id"), it->boot},
                            {QStringLiteral("wall_ms"), double(recordedAt.toMSecsSinceEpoch())}};
        for (auto f = it->fields.constBegin(); f != it->fields.constEnd(); ++f)
            if (!e.contains(f.key())) e.insert(f.key(), f.value());  // format 2: pci, code, ts_us …
        if (!diagnostichistory::fullBoot(it->boot.toStdString()).empty())
            e.insert(QStringLiteral("seq"), qint64(it->seq));
        auto *item = new QTreeWidgetItem({it->time.left(16),
                                           level == QLatin1String("critical") ? tr("Critical") :
                                           level == QLatin1String("error") ? tr("Error") : tr("Notice"),
                                           it->kind.toUpper(), technicalEvents_->isChecked() ? original : friendlyEvent(e)});
        item->setToolTip(3, tr("Saved record (may be from a previous boot):\n%1\n%2").arg(original, raw));
        item->setData(0, Qt::UserRole + 2, dayFilter_);
        item->setData(0, Qt::UserRole + 3, true);
        item->setData(0, Qt::UserRole + 4, level);
        item->setData(0, Qt::UserRole, QJsonDocument(e).toJson(QJsonDocument::Compact));
        item->setData(0, Qt::UserRole + 5, original);
        for (int c = 0; c < 4; ++c) item->setForeground(c, QColor(levelColor(level)));
        glyphs::cell(item, 1, levelGlyph(level));
        glyphs::cell(item, 2, glyphs::eventKind(it->kind));
        list_->addTopLevelItem(item);
        historyRows_.append(item);
    }
}

void HealthTab::applyDayFilter() {
    int shown = 0;
    const auto component = componentFilter_->currentData().toString();
    QSet<QString> components;
    const QString needle = eventSearch_ ? eventSearch_->text().trimmed() : QString();
    const QString severity = severityFilter_ ? severityFilter_->currentData().toString() : QStringLiteral("all");
    for (int i = 0; i < list_->topLevelItemCount(); ++i) {
        QTreeWidgetItem *it = list_->topLevelItem(i);
        const QString level = it->data(0, Qt::UserRole + 4).toString();
        const bool dayMatch = dayFilter_.isEmpty() || it->data(0, Qt::UserRole + 2).toString() == dayFilter_;
        if (dayMatch) components.insert(it->text(2));
        const bool levelMatch = severity == QLatin1String("all") || severity == level ||
                                (severity == QLatin1String("other") && level != QLatin1String("critical") && level != QLatin1String("error"));
        const bool textMatch = needle.isEmpty() ||
                               (it->text(2) + QLatin1Char(' ') + it->text(3) + QLatin1Char(' ') + it->toolTip(3))
                                   .contains(needle, Qt::CaseInsensitive);
        const bool show = dayMatch && levelMatch && textMatch && (component.isEmpty() || it->text(2) == component);
        if (it->isHidden() == show) it->setHidden(!show);
        if (show) ++shown;
    }
    // Retain an active filter when switching dates, even on an empty day.
    if (!component.isEmpty()) components.insert(component);
    QStringList names = components.values();
    names.sort();
    const QSignalBlocker block(componentFilter_);
    for (int i = 1; i < componentFilter_->count(); ++i) {
        if (i > names.size() || componentFilter_->itemData(i).toString() != names.at(i - 1)) {
            while (componentFilter_->count() > i) componentFilter_->removeItem(i);
            break;
        }
    }
    for (int i = componentFilter_->count() - 1; i < names.size(); ++i) {
        componentFilter_->addItem(names.at(i), names.at(i));
        if (theme::experimentalEnabled()) componentFilter_->setItemIcon(componentFilter_->count() - 1, glyphs::icon(glyphs::eventKind(names.at(i))));
    }
    componentFilter_->setCurrentIndex(component.isEmpty() ? 0 : names.indexOf(component) + 1);
    if (list_->currentItem() && list_->currentItem()->isHidden()) list_->setCurrentItem(nullptr);
    clearFilters_->setVisible(!component.isEmpty() || !dayFilter_.isEmpty() || !needle.isEmpty() || severity != QLatin1String("all"));
    if (historyRead_.pending())
        dayInfo_->setText(tr("Loading records for %1…").arg(dayFilter_));
    else if (dayFilter_.isEmpty())
        dayInfo_->setText(tr("%1 events shown from this session. Select a day to inspect saved history.").arg(shown));
    else if (shown == 0)
        dayInfo_->setText(tr("%1: No matching saved records are available. Logs may have rotated or been cleared.").arg(dayFilter_));
    else
        dayInfo_->setText(tr("%1: %2 matching records (saved history and current session). Click the day again to clear the date filter.")
                             .arg(dayFilter_).arg(shown));
    if (!dayFilter_.isEmpty() && dayHistoryLimited_)
        dayInfo_->setText(dayInfo_->text() + QLatin1Char(' ') + tr("Some saved history is outside the scan or display limits, or could not be read."));
}

QString HealthTab::friendlyEvent(const QJsonObject &e) {
    const QString kind = e.value(QStringLiteral("kind")).toString().toLower();
    const int code = e.value(QStringLiteral("code")).toInt();
    if (kind == QLatin1String("xid")) {
        if (code == 154 || e.value(QStringLiteral("title")).toString().contains(QStringLiteral("Xid 154")))
            return tr("NVIDIA GPU entered recovery (see previous error)");
        if (code == 79 || e.value(QStringLiteral("title")).toString().contains(QStringLiteral("Xid 79")))
            return tr("NVIDIA GPU communication was lost");
        return tr("NVIDIA graphics driver reported a GPU error");
    }
    if (kind == QLatin1String("gsp")) return tr("NVIDIA GPU firmware stopped responding");
    if (kind == QLatin1String("mce")) return tr("Processor reported a hardware error");
    if (kind == QLatin1String("aer")) return tr("A PCIe device reported a connection error");
    if (kind == QLatin1String("lockup")) return tr("A CPU core or kernel task stopped responding");
    if (kind == QLatin1String("nvme")) return tr("Storage device reported an error");
    if (kind == QLatin1String("fs")) return tr("File system reported a data or metadata error");
    if (kind == QLatin1String("f2fs")) return tr("F2FS reported an integrity, checkpoint or I/O error");
    if (kind == QLatin1String("igpu")) return tr("Integrated graphics reported a problem");
    if (kind == QLatin1String("amdgpu")) return tr("AMD graphics hung and was reset");
    if (kind == QLatin1String("wifi")) return tr("Wireless device or firmware reported a problem");
    if (kind == QLatin1String("bluetooth")) return tr("Bluetooth firmware or controller reported a failure");
    if (kind == QLatin1String("thermal")) return tr("A temperature-related warning was recorded");
    if (kind == QLatin1String("oom")) return tr("System ran out of available memory");
    if (kind == QLatin1String("oops")) return tr("A kernel error or warning was recorded");
    if (kind == QLatin1String("d3cold")) return tr("GPU power-state transition reported a problem");
    return e.value(QStringLiteral("title")).toString();
}

QJsonObject HealthTab::eventOf(const QTreeWidgetItem *item) const {
    if (!item) return {};
    return QJsonDocument::fromJson(item->data(0, Qt::UserRole).toByteArray()).object();
}

void HealthTab::showEventDetail() {
    if (!eventDetail_) return;
    auto *row = static_cast<QHBoxLayout *>(eventActions_->layout());
    while (QLayoutItem *item = row->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    eventActions_->setVisible(false);
    const QJsonObject e = eventOf(list_->currentItem());
    if (e.isEmpty()) { eventDetail_->clear(); return; }
    eventDetail_->setHtml(eventinfo::html(e, friendlyEvent(e)));
    QList<QPair<QString, std::function<void()>>> actions;
    if (e.contains(QStringLiteral("seq")) && !e.value(QStringLiteral("boot_id")).toString().isEmpty())
        actions.append({tr("Show in kernel log"), [this, e] { showInKlog(e); }});
    actions << eventActions(e);
    if (theme::experimentalEnabled()) row->addStretch(1);
    for (const auto &[label, act] : std::as_const(actions)) {
        auto *b = new QPushButton(label);
        connect(b, &QPushButton::clicked, this, act);
        row->addWidget(b);
    }
    row->addStretch(1);
    eventActions_->setVisible(!actions.isEmpty());
}

QList<QPair<QString, std::function<void()>>> HealthTab::eventActions(const QJsonObject &e) {
    const QString kind = e.value(QStringLiteral("kind")).toString();
    const int code = e.value(QStringLiteral("code")).toInt();
    const QString title = e.value(QStringLiteral("title")).toString();
    QList<QPair<QString, std::function<void()>>> out;
    // The page the event points to, only when there is something to do there now.
    static const QList<int> gpuCurveXids{13, 31, 43, 62, 119, 120};
    if (kind == QLatin1String("d3cold") || (kind == QLatin1String("xid") && code == 79)) {
        if (auto *dgpu = pageByKey(QStringLiteral("dgpu"))) out.append({tr("Open dGPU power"), [this, dgpu] { showPage(dgpu); }});
    } else if (kind == QLatin1String("xid") && gpuCurveXids.contains(code) && CurvePage::currentState(QStringLiteral("gpu")) != QLatin1String("stock")) {
        out.append({tr("Reset GPU curve to stock"), [this, title] { curves_->resetGpuCurve(title); }});
    } else if ((kind == QLatin1String("mce") || kind == QLatin1String("lockup")) && CurvePage::currentState(QStringLiteral("cpu")) != QLatin1String("stock")) {
        out.append({tr("Open the CPU curve tab"), [this] { Q_EMIT openTab(sysinfo::isIntel() ? QStringLiteral("Intel Undervolt") : QStringLiteral("Ryzen Curve")); }});
    } else if (kind == QLatin1String("nvme") || kind == QLatin1String("fs") || kind == QLatin1String("f2fs")) {
        if (auto *smart = findChild<SmartPage *>()) out.append({tr("Open SMART"), [this, smart] { showPage(smart); }});
    }
    return out;
}

void HealthTab::updateRelated(const QString &pageKey) {
    auto *row = static_cast<QHBoxLayout *>(relatedBar_->layout());
    while (QLayoutItem *item = row->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    const auto targets = toolcatalog::relatedForPage(pageKey);
    // Studio: every page opens with its picture, its name and what it answers; the related tools stand at the right.
    // The overview has its verdict there, a tool its own bar.
    if (theme::experimentalEnabled()) {
        const bool own = pageKey == QLatin1String("overview") || (pageKey == QLatin1String("tools") && toolMode_->currentIndex() == 1);
        relatedBar_->setVisible(!own);
        row->setSpacing(theme::GAP_S);
        QString title;
        if (auto *page = pageByKey(pageKey)) title = pageItems_.value(page)->data(0, PAGE_NAME).toString();
        auto *name = new QLabel(title);
        name->setProperty("role", "heading");
        auto *about = new pageparts::Note(820);
        about->setText(pageAbout(pageKey));
        about->setProperty("tone", "muted");
        about->setWordWrap(true);
        name->setProperty("role", "title");
        auto *words = new QWidget;
        auto *lines = new QVBoxLayout(words);
        lines->setContentsMargins(0, 0, 0, 0);
        lines->setSpacing(0);
        lines->addWidget(name);
        lines->addWidget(about);
        auto *head = pageparts::strip({new dials::GlyphTile(pageGlyph(pageKey), 40), words}, theme::GAP_M);
        if (targets.isEmpty()) { row->addWidget((new pageparts::ActionBar(nullptr, head, nullptr))->bare()); return; }
        row->setProperty("head", QVariant::fromValue(static_cast<QObject *>(head)));
    }
    if (targets.isEmpty()) { relatedBar_->hide(); return; }
    auto *button = new QPushButton(pageKey == QLatin1String("kernelparams") ? tr("Change settings") : tr("Related tools"));
    glyphs::button(button, "wrench");
    auto *menu = new QMenu(button);
    for (const QString &target : targets) {
        QString name = targetLabel(target);
        if (name.isEmpty()) continue;
        if (target.startsWith(QLatin1String("tool:"))) {
            const auto notes = toolcatalog::badges(toolcatalog::tool(target.mid(5)).flags);
            if (!notes.isEmpty()) name += QStringLiteral(" · ") + notes.join(QStringLiteral(" · "));
        }
        auto *action = menu->addAction(name.replace(QLatin1Char('&'), QStringLiteral("&&")), this, [this, target] {
            QTimer::singleShot(0, this, [this, target] { followNavigationTarget(target); });
        });
        if (theme::experimentalEnabled())
            action->setIcon(glyphs::icon(target.startsWith(QLatin1String("tool:")) ? toolGlyph(target.mid(5)) : pageGlyph(target.mid(5))));
    }
    button->setMenu(menu);
    if (theme::experimentalEnabled()) {
        button->setVisible(!menu->isEmpty());
        row->addWidget((new pageparts::ActionBar(nullptr, qobject_cast<QWidget *>(row->property("head").value<QObject *>()), button))->bare());
    } else {
        row->addStretch(1);
        row->addWidget(button);
    }
    if (theme::experimentalEnabled()) return;
    relatedBar_->setVisible(!menu->isEmpty());
}

void HealthTab::explainEvent(const QJsonObject &e) {
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("eventExplanation"));
    dialog.setWindowTitle(tr("Event Explanation"));
    dialog.resize(640, 520);
    auto *v = new QVBoxLayout(&dialog);
    auto *view = new QTextBrowser;
    view->setOpenLinks(false);
    view->setHtml(eventinfo::html(e, friendlyEvent(e)) +
                  QStringLiteral("<p style='color:%1'>%2</p>").arg(QLatin1String(theme::MUTED),
                      tr("Reported as: %1").arg(e.value(QStringLiteral("title")).toString()).toHtmlEscaped()));
    v->addWidget(view, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *copy = buttons->addButton(tr("Copy"), QDialogButtonBox::ActionRole);
    connect(copy, &QPushButton::clicked, &dialog, [view] { QApplication::clipboard()->setText(view->toPlainText()); });
    if (e.contains(QStringLiteral("seq")) && !e.value(QStringLiteral("boot_id")).toString().isEmpty()) {
        auto *klog = buttons->addButton(tr("Show in kernel log"), QDialogButtonBox::ActionRole);
        connect(klog, &QPushButton::clicked, &dialog, [this, e, &dialog] { dialog.accept(); showInKlog(e); });
    }
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    v->addWidget(buttons);
    dialog.exec();
}

void HealthTab::showInKlog(const QJsonObject &e) {
    klog_->showAt(e.value(QStringLiteral("boot_id")).toString(), quint64(e.value(QStringLiteral("seq")).toDouble()));
    showPage(klog_);
}

void HealthTab::eventMenu(const QPoint &pos) {
    QTreeWidgetItem *it = list_->itemAt(pos);
    if (!it) return;
    if (it->data(0, Qt::UserRole + 3).toBool()) {
        QMenu menu(this);
        const QJsonObject saved = eventOf(it);
        if (!saved.isEmpty()) {
            menu.addAction(tr("Explain this event"), this, [this, saved] { explainEvent(saved); });
            menu.addAction(tr("Hardware Incident Timeline…"), this, [this, saved] {
                insights::showIncident(this, tr("Hardware Incident Timeline"), saved);
            });
        }
        menu.addAction(tr("Copy saved record"), this, [record = it->toolTip(3)] {
            QApplication::clipboard()->setText(record);
        });
        menu.exec(list_->viewport()->mapToGlobal(pos));
        return;
    }
    const QJsonObject e = QJsonDocument::fromJson(it->data(0, Qt::UserRole).toByteArray()).object();
    const QString kind = e.value(QStringLiteral("kind")).toString();
    QMenu menu(this);
    menu.addAction(tr("Explain this event"), this, [this, e] { explainEvent(e); });
    menu.addAction(tr("Show in kernel log"), this, [this, e] { showInKlog(e); });
    menu.addAction(tr("Hardware Incident Timeline…"), this, [this, e] {
        insights::showIncident(this, tr("Hardware Incident Timeline"), e);
    });
    menu.addAction(tr("Copy event and explanation"), this, [e] {
        QTextBrowser tmp;
        tmp.setHtml(eventinfo::html(e, friendlyEvent(e)));
        QApplication::clipboard()->setText(tmp.toPlainText());
    });
    menu.addAction(tr("Show only %1 events").arg(kind.toUpper()), this, [this, kind] { componentFilter_->setCurrentIndex(std::max(0, componentFilter_->findData(kind.toUpper()))); });
    menu.addSeparator();
    for (const auto &[label, act] : eventActions(e)) menu.addAction(label, this, act);
    menu.exec(list_->viewport()->mapToGlobal(pos));
}

void HealthTab::updateSummary() {
    const int errors = unreviewed_;
    review_->setEnabled(errors > 0);
    const QString label = errors ? tr("%1 reported event(s) to review").arg(errors) :
                                   tr("No new events to review");
    summary_->setText(label);
    theme::setLiveSheet(summary_, [errors] { return QStringLiteral("color:%1").arg(errors ? theme::WARN : theme::OK); });
    if (monitorItem_) monitorItem_->setText(0, monitorItem_->data(0, PAGE_NAME).toString() + (errors ? QStringLiteral("  (%1)").arg(errors > 99 ? QStringLiteral("99+") : QString::number(errors)) : QString()));
    summary_->setToolTip(tr("Counts events since startup, or since they were last marked reviewed. "
                            "Reviewing does not resolve underlying issues or erase saved history."));
}

QString HealthTab::logPath() {
    return diagsrc::savedLogPath(diagsrc::SavedLog::Health);
}

bool HealthTab::persist(const QJsonArray &ev, const QString &bootId) {
    savedBoot_ = bootId;
    QStringList lines;
    quint64 top = savedSeq_;
    for (const QJsonValue &v : ev) {
        const QJsonObject e = v.toObject();
        const auto seq = quint64(e.value(QStringLiteral("seq")).toInteger());
        if (seq <= savedSeq_) continue;
        top = std::max(top, seq);
        const auto eventMs = e.value(QStringLiteral("wall_ms")).toInteger();
        if (!eventMs) {
            logInfo_->setText(tr("Could not determine the event time."));
            return false;
        }
        auto title = e.value(QStringLiteral("title")).toString();
        auto message = e.value(QStringLiteral("text")).toString();
        for (QString *field : {&title, &message}) {
            field->replace(QLatin1Char('\n'), QStringLiteral(" ⏎ "));
            field->replace(QLatin1Char('\r'), QStringLiteral(" ⏎ "));
            field->replace(QLatin1Char('\t'), QLatin1Char(' '));  // a tab starts the format-2 fields
        }
        lines << QStringLiteral("%1  boot=%2 seq=%3  %4 %5  %6  |  %7%8")
                     .arg(QDateTime::fromMSecsSinceEpoch(eventMs).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")))
                     .arg(savedBoot_).arg(seq)
                     .arg(e.value(QStringLiteral("level")).toString().toUpper(), -8)
                     .arg(e.value(QStringLiteral("kind")).toString().toUpper(), -6)
                     .arg(title, message, diagsrc::eventFieldsSuffix(e));
    }
    if (lines.isEmpty()) return true;
    const QByteArray bytes = (lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
    if (!diagsrc::appendSavedLog(diagsrc::SavedLog::Health, bytes, LOG_MAX_BYTES)) {
        logInfo_->setText(tr("Could not write the saved log."));
        return false;
    }
    savedSeq_ = top;
    updateLogInfo();
    return true;
}

void HealthTab::updateLogInfo() {
    const QFileInfo a(logPath()), b(logPath() + QStringLiteral(".1"));
    const qint64 sz = (a.exists() ? a.size() : 0) + (b.exists() ? b.size() : 0);
    logInfo_->setText(sz ? tr("Saved log (all boots): %1 · %2 KiB").arg(a.absoluteFilePath()).arg((sz + 1023) / 1024)
                         : tr("Saved log: empty — new kernel errors are appended to %1").arg(a.absoluteFilePath()));
}
