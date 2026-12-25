#include "operationevents.h"
#include "consolelog.h"
#include "privileged.h"
#include "mainwindow.h"
#include <QFile>
#include <QFrame>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QLayoutItem>
#include <QPushButton>
#include <QFont>
#include <QScreen>
#include <QFontMetrics>
#include <QHash>
#include "acpievents.h"
#include "amdgputab.h"
#include "fwattrtab.h"
#include "hometab.h"
#include "inteltab.h"
#include "lazywidget.h"
#include "lighting.h"
#include "lightingpages.h"
#include "lightingtab.h"
#include "reactivelighting.h"
#include "lightingaccess.h"
#include "nvidiatab.h"
#include "optimizetab.h"
#include "ryzentab.h"
#include "scenes.h"
#include "scenestab.h"
#include "shortcuts.h"
#include "sysinfo.h"
#include "theme.h"
#include "tray.h"
#include "runtimehealth.h"
#include "zone4tab.h"
#include "healthtab.h"
#include "perfprobe.h"
#include "launcherwatch.h"
#include "driftwatch.h"
#include "smartwatch.h"
#include "coolingpage.h"
#include "lidwatch.h"
#include "firstrunwizard.h"
#include "batterypage.h"
#include "presetapprovals.h"
#include "whatsnew.h"
#include "mangohud.h"
#include "platformprofile.h"
#include "trialbar.h"
#include "backuppage.h"
#include "cosearchdialog.h"
#include "cpustressbox.h"
#include "testingpage.h"
#include "gpustressbox.h"
#include "memtestbox.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QPointer>
#include "uinavigator.h"
#include "unlock.h"
#include "privileged.h"
#include <QMenu>
#include <QToolButton>
#include "navigationtargets.h"
#include "tuningnavigation.h"
#include "toolcatalog.h"
#include "experimentalui.h"
#include <QApplication>
#include <QProcess>
#include <QStandardPaths>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QAction>
#include <QStatusBar>
#include <QKeySequence>
#include <QMenu>
#include <QSettings>
#include <QSplitter>
#include <QSplitterHandle>
#include <QSet>
#include <QCursor>
#include <QShortcut>
#include <QStandardPaths>
#include <QToolButton>
#include <QLabel>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QDateTime>
#include <QPlainTextEdit>
#include <QStyle>
#include <utility>
#include <malloc.h>
#include <algorithm>

// glibc keeps heap freed by the window's tabs, dialogs and previews mapped;
// once it is back in the tray, hand that memory to the kernel.
static void trimHeap() { ::malloc_trim(0); }
/// Height of the lock at the foot of the experimental rail, and the upper limit of the three rows under it
/// (operations, favorites, hide labels): the style sheet sets those a little lower.
static constexpr int RAIL_BOX_HEIGHT = 32;

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
    perfprobe::HealthSpan windowPerf("mainwindow_ctor_body");
    setWindowTitle("Centurion");
    theme::bindPresentation(this, [this] { setWindowIcon(appIcon()); });
    // A compact, independent shell in experimental mode. The old shell remains
    // completely intact under Classic; the device pages are exactly the same.
    const QSize preferred(theme::experimentalEnabled() ? 1480 : 1080, theme::experimentalEnabled() ? 720 : 700);
    const QScreen *screen = QApplication::primaryScreen();
    resize(screen ? preferred.boundedTo(screen->availableGeometry().size() - QSize(24, 48)) : preferred);
    setMinimumSize(620, 420);

    tabs_ = new QTabWidget;
    tabs_->setObjectName("mainTabs");  // header-band styling in theme.cpp
    tabs_->setAttribute(Qt::WA_StyledBackground, true);  // paint the band behind the tab bar
    tabs_->tabBar()->setAttribute(Qt::WA_StyledBackground, true);  // ...and the selector rail behind the tabs
    tabs_->setDocumentMode(true);
    tabs_->setUsesScrollButtons(true);
    // Writing new values requires an explicit unlock from this button.
    lockButton_ = new QToolButton;
    lockButton_->setObjectName(QStringLiteral("lockButton"));
    lockButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    lockButton_->setIconSize(QSize(22, 22));
    lockButton_->setMinimumHeight(36);
    lockButton_->setCursor(Qt::PointingHandCursor);
    lockButton_->setPopupMode(QToolButton::MenuButtonPopup);
    auto *lockMenu = new QMenu(lockButton_);
    lockMenu->addAction(tr("Set or change unlock PIN…"), this, [this] { unlock::Manager::instance().changePin(this); });
    lockButton_->setMenu(lockMenu);
    auto showLock = [this](bool on) {
        lockButton_->setIcon(sessionLockIcon(on));
        lockButton_->setText(on ? tr("Unlocked") : tr("Locked"));
        lockButton_->setToolTip((on ? tr("New values can be written. Click to lock. The window locks when closed or after 10 minutes without input.")
                                    : tr("Writing new values (undervolt, curves, power limits, kernel tunables) needs the PIN. Click to unlock."))
                                + QStringLiteral("\n") + tr("Set or change the PIN: the arrow next to this button."));
    };
    theme::bindPresentation(lockButton_, [showLock] { showLock(unlock::Manager::instance().unlocked()); });
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, lockButton_, showLock);
    connect(lockButton_, &QToolButton::clicked, this, [this] {
        auto &m = unlock::Manager::instance();
        if (m.unlocked()) m.lock(false); else m.requestUnlock(this);
    });
    if (!theme::experimentalEnabled()) setCentralWidget(tabs_);
    if (!theme::experimentalEnabled()) tabs_->setCornerWidget(lockButton_, Qt::TopRightCorner);
    if (!theme::experimentalEnabled()) {
        // Classic retains its original header, tab strip and positioning.
        mark_ = new QWidget(tabs_);
        mark_->setObjectName("appMark");
        mark_->setToolTip(QStringLiteral("Centurion " CENTURION_VERSION));
        auto *markRow = new QHBoxLayout(mark_);
        markRow->setContentsMargins(0, 0, 0, 0);
        markRow->setSpacing(theme::BRAND_GAP);
        auto *markIcon = new QLabel;
        theme::bindPresentation(markIcon, [markIcon] { markIcon->setPixmap(appIcon().pixmap(QSize(theme::BRAND_ICON, theme::BRAND_ICON))); });
        auto *wordmark = new QLabel(QStringLiteral("Centurion"));
        wordmark->setObjectName("appWordmark");
        markRow->addWidget(markIcon);
        markRow->addWidget(wordmark);
    }

    home_ = new HomeTab;
    tabs_->addTab(home_, tr("Home"));
    connect(home_, &HomeTab::openPageRequested, this, &MainWindow::showTab);
    connect(home_, &HomeTab::navigationPreferencesRequested, this, &MainWindow::showNavigationPreferences);
    const int scenesAt = tabs_->count();  // Scenes sits right after Home
    // Every tab below exists only where its hardware/firmware interface does,
    // so nobody is offered a control their machine can't honour.
    if (FwattrTab::present()) {
        fwattr_ = new FwattrTab;
        tabs_->addTab(fwattr_, tr("Firmware"));
        // Switching to Custom on Home unlocks this tab immediately (not after its poll).
        connect(home_, &HomeTab::profileChanged, fwattr_, &FwattrTab::refreshLockState);
    }
    // One CPU voltage tab per vendor: Curve Optimizer (AMD SMU) or the
    // OC-mailbox undervolt tab (Intel). The other one is never created, so
    // nothing polls ryzen_smu on Intel or touches MSR 0x150 on AMD.
    // Curve Optimizer exists from Zen 3 mobile on (family 0x19 Zen 3/4, 0x1A Zen 5);
    // Renoir/Picasso (0x17) have no per-core CO, so no tab there.
    const int cpuFamily = [] {
        QFile f(QStringLiteral("/proc/cpuinfo"));
        if (!f.open(QIODevice::ReadOnly)) return 0;
        // procfs reports size 0, so QFile::atEnd() is true before the first
        // read — a readLine() loop never ran and the tab vanished. The field
        // is in the first processor block, well within 4 KiB.
        for (const QByteArray &l : f.read(4096).split('\n'))
            if (l.startsWith("cpu family")) return l.mid(l.indexOf(':') + 1).trimmed().toInt();
        return 0;
    }();
    if (sysinfo::isAmd() && cpuFamily >= 0x19) {
        ryzen_ = new RyzenTab;
        tabs_->addTab(ryzen_, tr("Ryzen Curve"));
    } else if (sysinfo::isIntel()) {
        intel_ = new IntelTab;
        tabs_->addTab(intel_, tr("Intel Undervolt"));
    }
    if (NvidiaTab::present()) {
        nvidia_ = newNvidiaTab();
        tabs_->addTab(nvidia_, tr("NVIDIA Curve"));
    }
    // AMD GPU tuning: discrete Radeon or the CPU's integrated graphics (Hybrid mode).
    if (AmdGpuTab::present()) {
        amdgpu_ = new AmdGpuTab;
        tabs_->addTab(amdgpu_, tr("AMD GPU"));
    }
    optimize_ = new OptimizeTab;
    tabs_->addTab(optimize_, tr("Optimizations"));
    const bool spectrum = lighting::present();
    const bool zone4 = !spectrum && lighting::zone4Present();
    const bool liveLighting = lighting::lampArrayPresent();
    if (spectrum || zone4 || liveLighting) {
        lightingAccess_ = new LightingAccess(this);
        connect(&unlock::Manager::instance(), &unlock::Manager::changed, lightingAccess_, [this](bool unlocked) {
            if (!unlocked) lightingAccess_->release();
        });
    }
    if (liveLighting) reactiveLighting_ = new ReactiveLighting(*lightingAccess_, this);
    // Per-key RGB keyboard (Legion Gen10 Spectrum controller) — only when present.
    if (spectrum) {
        lighting_ = new LightingTab(*lightingAccess_);
        tabs_->addTab(lighting_, tr("Lighting"));
        auto *layout = static_cast<QVBoxLayout *>(lighting_->layout());
        layout->insertWidget(0, lightingAccess_->controls(lighting_));
        if (reactiveLighting_) {
            lighting_->addPage(reactiveLighting_->liveEffectsPage(lighting_), QStringLiteral("live"), tr("Live effects"),
                               tr("Sound and screen effects"));
            lighting_->addPage(reactiveLighting_->resourcePage(lighting_), QStringLiteral("resource"),
                               tr("Resource Reactive"), tr("System load and sensors as key gauges"));
        }
        lighting_->restorePage();
        // Fn+Space cycles the brightness inside the EC; its WMI notification (d0 and e8, both per press) is the
        // only sign of it. Coalesced, and late enough for the controller to report the new level.
        auto *acpi = new AcpiEvents(this);
        auto *fnSpace = new QTimer(this);
        fnSpace->setSingleShot(true);
        fnSpace->setInterval(300);
        connect(fnSpace, &QTimer::timeout, lighting_, &LightingTab::refreshIfClean);
        connect(acpi, &AcpiEvents::received, fnSpace, [fnSpace](const QString &, const QString &, uint type, uint) {
            if (type == 0xd0 || type == 0xe8) fnSpace->start();
        });
    } else if (zone4) {
        // Older 4-zone RGB keyboard: its own, much smaller page under the same tab name.
        auto *zone = new Zone4Tab(*lightingAccess_);
        if (reactiveLighting_) {
            // The zones, live effects and Resource Reactive as sections under the access bar.
            auto *page = new QWidget;
            auto *layout = new QVBoxLayout(page);
            layout->addWidget(lightingAccess_->controls(page));
            auto *pages = new LightingPages(page);
            pages->addPage(zone, QStringLiteral("zones"), tr("Zones"), tr("Effect, brightness and four zone colours"));
            pages->addPage(reactiveLighting_->liveEffectsPage(pages), QStringLiteral("live"), tr("Live effects"),
                           tr("Sound and screen effects"));
            pages->addPage(reactiveLighting_->resourcePage(pages), QStringLiteral("resource"), tr("Resource Reactive"),
                           tr("System load and sensors as key gauges"));
            pages->restore();
            layout->addWidget(pages, 1);
            tabs_->addTab(page, tr("Lighting"));
        } else {
            tabs_->addTab(zone, tr("Lighting"));
            static_cast<QVBoxLayout *>(zone->layout())->insertWidget(0, lightingAccess_->controls(zone));
        }
    } else if (reactiveLighting_) {
        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        layout->addWidget(lightingAccess_->controls(page));
        auto *pages = new LightingPages(page);
        pages->addPage(reactiveLighting_->liveEffectsPage(pages), QStringLiteral("live"), tr("Live effects"),
                       tr("Sound and screen effects"));
        pages->addPage(reactiveLighting_->resourcePage(pages), QStringLiteral("resource"), tr("Resource Reactive"),
                       tr("System load and sensors as key gauges"));
        pages->restore();
        layout->addWidget(pages, 1);
        tabs_->addTab(page, tr("Lighting"));
    }
    if (reactiveLighting_) reactiveLighting_->restoreSaved();
    perfprobe::HealthSpan healthPerf("health_ctor");
    health_ = new HealthTab;
    healthPerf.finish();
    perfprobe::watchHealth(health_);
    perfprobe::HealthSpan healthAttachPerf("health_attach");
    tabs_->addTab(health_, tr("Health"));
    // Settings that calibration and Autotune never touch live with the system tools, not on Optimizations.
    health_->addToolPage(optimize_->homePage(QStringLiteral("network")), tr("Network Tuning"), QStringLiteral("Network tuning"));
    health_->addToolPage(optimize_->homePage(QStringLiteral("storage")), tr("Storage Tuning"), QStringLiteral("Storage tuning"));
    health_->addToolPage(optimize_->homePage(QStringLiteral("kernel")), tr("Kernel Tuning"), QStringLiteral("Kernel tuning"));
    // Cooling's fan max test drives the fans through the Home tab's own controls (the same calls as the tray menu).
    {
        HomeTab *home = home_;
        health_->cooling()->setFanControls(FanControls{
            [home] {
                QList<QPair<QString, int>> out;
                for (const HomeTab::FanInfo &f : home->fanInfo()) out << qMakePair(f.key, f.target);
                return out;
            },
            [home] { return home->fansMaxMode(); },
            [home] { return home->fanBusy(); },
            [home] { return home->setAllFansMax(); },
            [home] {
                const auto fans = home->fanInfo();
                if (fans.isEmpty()) return false;
                for (const HomeTab::FanInfo &f : fans) if (f.max <= 0 || f.target < f.max) return false;
                return true;
            },
            [home] { home->setAllFansAuto(); },
            [home](const QString &key, int rpm) { home->setFanTarget(key, rpm); },
        });
    }
    connect(health_, &HealthTab::levelChanged, home_, &HomeTab::setHealthLevel);
    connect(health_, &HealthTab::openTab, this, &MainWindow::showTab);
    healthAttachPerf.finish();

    // The dGPU can come back after start-up (iGPU-only → Default, "Bring NVIDIA back").
    connect(home_, &HomeTab::dgpuRestored, this, &MainWindow::ensureNvidiaTab);
    connect(home_, &HomeTab::setupWizardRequested, this, [this] { FirstRunWizard::showFor(this); });
    connect(home_, &HomeTab::whatsNewRequested, this, [this] { whatsnew::show(this, false, [this] { showApprovalList(false); }); });
    connect(optimize_, &OptimizeTab::presetApprovalCheckRequested, this, &MainWindow::checkPresetApprovals);
    connect(optimize_, &OptimizeTab::waitingApprovalsRequested, this, [this] { showApprovalList(false); });
    QTimer::singleShot(0, this, &MainWindow::checkPresetApprovals);

    scenes_ = new SceneEngine(this);
    home_->setSceneEngine(scenes_);
    optimize_->setSceneEngine(scenes_);
    if (auto *battery = health_->findChild<BatteryPage *>(); battery && scenes_->watchesPowerSupplies()) {
        connect(scenes_, &SceneEngine::powerSupplyEvent, battery, &BatteryPage::sampleUsbPower);
        battery->usePowerEvents();
    }
    shortcuts_ = new GlobalShortcuts(scenes_, this);
    shortcuts_->sync();  // talks to the portal only when a scene has a shortcut
    auto *sceneState = new SceneTabState(scenes_);
    tabs_->insertTab(scenesAt, new LazyWidget([this, sceneState] { return new ScenesTab(this, sceneState); }), tr("Scenes"));
    connect(scenes_, &SceneEngine::transactionState, this, [this](const QString &id, const QString &scene, const QString &step, const QString &state) {
        operationHistory_ << QStringLiteral("%1 · %2 · %3 · %4 · %5").arg(QDateTime::currentDateTime().toString(Qt::ISODate), id, scene, scenes::stepLabel(step), scenes::outcomeLabel(state));
        while (operationHistory_.size() > 200) operationHistory_.removeFirst();
        Q_EMIT operationHistoryChanged();
    });
    // MangoHud overlay line: kept in a file the overlay's `exec=cat` reads (see mangohud.h).
    connect(scenes_, &SceneEngine::finished, this, &MainWindow::updateOverlay);
    // The same mode can have new firmware/PBO values after scene application.
    if (ryzen_) connect(scenes_, &SceneEngine::finished, ryzen_, &RyzenTab::refreshAdvanced, Qt::QueuedConnection);
    if (ryzen_) connect(scenes_, &SceneEngine::activeSceneChanged, ryzen_, &RyzenTab::refreshAdvanced, Qt::QueuedConnection);
    connect(scenes_, &SceneEngine::finished, this, [this](const QString &, bool ok, const QStringList &log) {
        if (!ok && privileged::coSearchActive() && log.contains(privileged::coSearchUnavailable()))
            statusBar()->showMessage(privileged::coSearchUnavailable(), 5000);
    });
    connect(scenes_, &SceneEngine::activeSceneChanged, this, &MainWindow::updateOverlay);
    connect(&pp::Watcher::instance(), &pp::Watcher::changed, this, &MainWindow::updateOverlay);
    connect(qApp, &QCoreApplication::aboutToQuit, this, [] { if (const QString f = mangohud::overlayFile(); !f.isEmpty()) QFile::remove(f); });
    updateOverlay();
    // This engine skips the GPU / Intel steps while a trial runs, so its own scenes never end a trial.
    // A scene applied outside the GUI (centurion-gamemode) has already written: end the GUI-owned
    // rollback timers so their revert does not undo it. Ryzen writes are serialized with the helper-owned trial.
    auto endTrials = [this](const QString &name) {
        const auto s = scenes::load(name);
        if (!s) return;
        auto cancelIn = [](QWidget *tab) { if (tab) for (TrialBar *t : tab->findChildren<TrialBar *>()) t->cancel(); };
        if (s->gpu.kind != scenes::Choice::Unchanged) cancelIn(nvidia_);
        if (s->cpu.kind != scenes::Choice::Unchanged) cancelIn(intel_);
    };
    connect(scenes_, &SceneEngine::activeSceneChanged, this, [endTrials](const QString &n, bool) { endTrials(n); });

    // Heroic / Bottles game detection (opt-in; no timer while off).
    launchers_ = new LauncherWatch(this);
    connect(optimize_, &OptimizeTab::detectLaunchersChanged, launchers_, &LauncherWatch::setEnabled);

    // Drift detector: settings Centurion applied that something else changed since.
    drift_ = new DriftWatch(this);
    connect(drift_, &DriftWatch::drift, this, [this](const QStringList &lines, const QString &culprits) {
        optimize_->setDrift(lines, culprits, [this] { drift_->reapply(); });
    });

    // Daily SMART sample (admins only) and its alerts.
    smart_ = new SmartWatch(this);
    // Lid shut for long while awake (warm in a bag): the tray warns once per closing.
    lid_ = new LidWatch(this);

    assignPageIds();
    if (theme::experimentalEnabled()) {
        arrangeTabs();
        installExperimentalShell();
    }
    connect(&operations::events(), &operations::Events::changed, this, &MainWindow::refreshCoSearchLock);
    // Keep startup history independent across the two shells. Migrate the old
    // Experimental preference without changing Classic's previous Home default.
    const QString workspace = theme::experimentalEnabled() ? QStringLiteral("ui/experimental/") : QStringLiteral("ui/classic/");
    QSettings startupSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    const QString defaultMode = theme::experimentalEnabled() && startupSettings.value(QStringLiteral("ui/restore_last_page"), true).toBool()
        ? QStringLiteral("last") : QStringLiteral("Home");
    const QString mode = startupSettings.value(workspace + QStringLiteral("startup"), defaultMode).toString();
    const QString last = mode == QLatin1String("last")
        ? startupSettings.value(workspace + QStringLiteral("last_page"), theme::experimentalEnabled() ? startupSettings.value(QStringLiteral("ui/last_page"), QStringLiteral("Home")) : QVariant(QStringLiteral("Home"))).toString() : mode;
    tabs_->setCurrentIndex(0);
    for (int i = 0; i < tabs_->count(); ++i)
        if (tabs_->isTabEnabled(i) && tabs_->tabBar()->tabData(i).toString() == last) { tabs_->setCurrentIndex(i); break; }
    syncExperimentalNavigation();
    connect(tabs_, &QTabWidget::currentChanged, this, [this, workspace](int i) {
        if (i < 0 || i >= tabs_->count()) return;
        syncExperimentalNavigation();
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
        settings.setValue(workspace + QStringLiteral("last_page"), tabs_->tabBar()->tabData(i).toString());
    });
    auto *navigationPreferences = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F")), this);
    navigationPreferences->setContext(Qt::WidgetWithChildrenShortcut);
    connect(navigationPreferences, &QShortcut::activated, this, &MainWindow::showNavigationPreferences);
    tabs_->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tabs_->tabBar(), &QWidget::customContextMenuRequested, this, [this] { showNavigationPreferences(); });
    QSettings windowSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    restoreGeometry(windowSettings.value(QStringLiteral("ui/window_geometry")).toByteArray());
    if (expRail_) setExperimentalCollapsed(expUserToggled_ ? expCollapsed_ : width() < 1010);
    connect(&operations::events(), &operations::Events::changed, this, &MainWindow::sampleOperations);
    connect(&operations::events(), &operations::Events::helperChanged, this, &MainWindow::operationHistoryChanged);
    sampleOperations();
    theme::setRestartGuard([window = QPointer<MainWindow>(this)] {
        if (!window) return true;
        const QStringList operations = window->activeOperations();
        if (!operations.isEmpty()) {
            QMessageBox::information(window.data(), window->tr("Restart deferred"),
                window->tr("Finish the active operations before restarting Centurion. Your preference is saved for the next start.")
                + QStringLiteral("\n\n") + operations.join(QLatin1Char('\n')));
            return false;
        }
        if (QMessageBox::question(window.data(), window->tr("Restart Centurion"),
            window->tr("Restarting discards unsaved editor changes. Continue?"), QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes) return false;
        if (!window || !window->activeOperations().isEmpty()) {
            if (window) QMessageBox::information(window.data(), window->tr("Restart deferred"), window->tr("An operation started while the confirmation was open. Restart later."));
            return false;
        }
        return true;
    });
    auto *operationsShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+O")), this);
    connect(operationsShortcut, &QShortcut::activated, this, &MainWindow::showOperations);
    pageHistory_.append(tabs_->currentWidget());
    pageHistoryPos_ = 0;
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        QWidget *page = tabs_->widget(index);
        if (!page || replayingPageHistory_ || pageHistory_.value(pageHistoryPos_) == page) return;
        pageHistory_ = pageHistory_.mid(0, pageHistoryPos_ + 1);
        pageHistory_.append(page);
        if (pageHistory_.size() > 50) pageHistory_.removeFirst();
        pageHistoryPos_ = int(pageHistory_.size()) - 1;
    });
    for (const int delta : {-1, 1}) {
        auto *shortcut = new QShortcut(QKeySequence(delta < 0 ? QStringLiteral("Alt+Left") : QStringLiteral("Alt+Right")), this);
        connect(shortcut, &QShortcut::activated, this, [this, delta] { stepPageHistory(delta); });
    }
    if (!theme::experimentalEnabled()) {
        auto *quick = new QShortcut(QKeySequence(QStringLiteral("Ctrl+K")), this);
        connect(quick, &QShortcut::activated, this, &MainWindow::showQuickNavigator);
    }
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
        if (isVisible() && !isMinimized())
            QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"))
                .setValue(QStringLiteral("ui/window_geometry"), saveGeometry());
    });
}

MainWindow::~MainWindow() {
    disconnect(&operations::events(), nullptr, this, nullptr);
}

NvidiaTab *MainWindow::newNvidiaTab() {
    auto *tab = new NvidiaTab;
    connect(tab, &NvidiaTab::gpuTestRequested, this, [this] {
        const int index = tabs_->indexOf(health_);
        if (index < 0 || !tabs_->isTabEnabled(index)) { uinavigator::showUnavailable(this); return; }
        tabs_->setCurrentIndex(index);
        health_->openGpuCoreTest();
    });
    return tab;
}

NvidiaTab *MainWindow::ensureNvidiaTab() {
    if (nvidia_ || !NvidiaTab::present()) return nvidia_;
    nvidia_ = newNvidiaTab();
    // Same place it has when present at start-up: before AMD GPU / Optimizations.
    const int at = tabs_->indexOf(amdgpu_ ? static_cast<QWidget *>(amdgpu_) : static_cast<QWidget *>(optimize_));
    tabs_->insertTab(at, nvidia_, tr("NVIDIA Curve"));
    tabW_ = -1;
    assignPageIds();
    if (theme::experimentalEnabled()) { arrangeTabs(); rebuildExperimentalNavigation(); }
    fitTabs();
    Q_EMIT nvidiaTabAdded();
    return nvidia_;
}

// Canonical page IDs are separate from their translated visible captions.
// We rearrange existing QTabWidget pages, never reparent or recreate them:
// Home, Health and all vendor-specific operations keep their connections,
// timers, system helpers and security guard rails.
static const QStringList &navigationPageIds() {
    static const QStringList names{QStringLiteral("Home"), QStringLiteral("Health"),
        QStringLiteral("Ryzen Curve"), QStringLiteral("Intel Undervolt"),
        QStringLiteral("NVIDIA Curve"), QStringLiteral("AMD GPU"), QStringLiteral("Firmware"),
        QStringLiteral("Optimizations"), QStringLiteral("Scenes"), QStringLiteral("Lighting")};
    return names;
}

void MainWindow::assignPageIds() {
    // The Scenes page is not SceneEngine; it is the remaining QTabWidget page.
    // Preserve every original tab, including fallback zone-lighting devices.
    const auto &originalNames = navigationPageIds();
    // Initial order at construction may differ; record their canonical IDs
    // once, before moving anything (Qt moves tabData along with the page).
    for (int i = 0; i < tabs_->count(); ++i) {
        if (!tabs_->tabBar()->tabData(i).isValid()) {
            QString id;
            for (const QString &n : originalNames)
                if (tabs_->tabText(i) == tr(n.toUtf8().constData())) { id = n; break; }
            if (!id.isEmpty()) tabs_->tabBar()->setTabData(i, id);
        }
    }
}

void MainWindow::arrangeTabs() {
    assignPageIds();
    const auto &originalNames = navigationPageIds();
    int target = 0;
    for (const QString &id : originalNames) {
        int from = -1;
        for (int i = 0; i < tabs_->count(); ++i)
            if (tabs_->tabBar()->tabData(i).toString() == id) { from = i; break; }
        if (from < 0) continue;
        if (from != target) tabs_->tabBar()->moveTab(from, target);
        // Shorten labels only where it helps; the full name is still in the
        // tooltip and the canonical ID used by HealthTab::openTab.
        const QString display = id == QLatin1String("Health") ? tr("Health Center")
                              : id == QLatin1String("Optimizations") ? tr("Optimize")
                              : id == QLatin1String("Ryzen Curve") ? tr("CPU Curve")
                              : id == QLatin1String("NVIDIA Curve") ? tr("GPU Curve")
                              : tr(id.toUtf8().constData());
        tabs_->setTabText(target, display);
        tabs_->setTabToolTip(target, display);
        ++target;
    }
    tabW_ = -1;
}

// A dedicated experimental shell, not a re-skinned tab strip. No duplicate
// widget instances: QTabWidget stays as the page stack (with its bar hidden),
// and the rail only selects pages that were actually created by hardware gates.
void MainWindow::installExperimentalShell() {
    auto *shell = new QWidget(this);
    shell->setObjectName(QStringLiteral("expShell"));
    auto *shellLayout = new QHBoxLayout(shell);
    shellLayout->setContentsMargins(0, 0, 0, 0);
    shellLayout->setSpacing(0);

    expSplitter_ = new QSplitter(Qt::Horizontal, shell);
    expSplitter_->setObjectName(QStringLiteral("expShellSplitter"));
    expSplitter_->setChildrenCollapsible(false);
    expSplitter_->setHandleWidth(6);
    shellLayout->addWidget(expSplitter_);
    expRail_ = new QFrame(expSplitter_);
    expRail_->setObjectName(QStringLiteral("expRail"));
    auto *rail = new QVBoxLayout(expRail_);
    rail->setContentsMargins(theme::GAP_S, theme::GAP_S, theme::GAP_S, theme::GAP_S);
    rail->setSpacing(theme::GAP_XS);
    auto *brand = new QWidget;
    auto *brandRow = new QHBoxLayout(brand);
    brandRow->setContentsMargins(theme::GAP_XS, theme::GAP_XS, 0, theme::GAP_S);
    brandRow->setSpacing(theme::GAP_S);
    auto *brandIcon = new QLabel;
    brandIcon->setObjectName(QStringLiteral("expBrandIcon"));
    theme::bindPresentation(brandIcon, [brandIcon] { brandIcon->setPixmap(appIcon().pixmap(26, 26)); });
    brandRow->addWidget(brandIcon);
    // Wordmark over the version: the rail's header reads as a product, not a label.
    auto *brandText = new QVBoxLayout;
    brandText->setContentsMargins(0, 0, 0, 0);
    brandText->setSpacing(0);
    expBrandLabel_ = new QLabel(QStringLiteral("CENTURION"));
    expBrandLabel_->setObjectName(QStringLiteral("expBrandLabel"));
    brandText->addWidget(expBrandLabel_);
    auto *brandVersion = new QLabel(QStringLiteral("v" CENTURION_VERSION));
    brandVersion->setObjectName(QStringLiteral("expBrandVersion"));
    brandText->addWidget(brandVersion);
    brandRow->addLayout(brandText);
    brandRow->addStretch();
    rail->addWidget(brand);

    auto *line = new QFrame;
    line->setObjectName(QStringLiteral("expRailDivider"));
    line->setFixedHeight(1);
    rail->addWidget(line);
    auto *navScroll = new QScrollArea;
    navScroll->setFrameShape(QFrame::NoFrame);
    navScroll->setWidgetResizable(true);
    navScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    navScroll->setObjectName(QStringLiteral("expNavScroll"));
    auto *nav = new QWidget;
    nav->setObjectName(QStringLiteral("expNavHost"));
    expNavLayout_ = new QVBoxLayout(nav);
    expNavLayout_->setContentsMargins(0, theme::GAP_XS, 0, 0);
    expNavLayout_->setSpacing(2);
    navScroll->setWidget(nav);
    rail->addWidget(navScroll, 1);
    expToggle_ = new QPushButton(tr("Collapse navigation"));
    expToggle_->setObjectName(QStringLiteral("expRailToggle"));
    expToggle_->setToolTip(tr("Expand or collapse navigation (Ctrl+B)"));
    connect(expToggle_, &QPushButton::clicked, this, [this] {
        expUserToggled_ = true;
        setExperimentalCollapsed(!expCollapsed_);
    });
    // The four rail controls share one box: same height, full rail width, a glyph plus a short label (the label
    // is dropped, the glyph kept, when the rail is collapsed; the tooltips say the rest).
    expOperations_ = new QPushButton;
    expOperations_->setObjectName(QStringLiteral("expRailAction"));
    expOperations_->setAccessibleName(tr("Active operations"));
    expOperations_->setToolTip(tr("Active operations") + QStringLiteral(" · Ctrl+Shift+O"));
    connect(expOperations_, &QPushButton::clicked, this, &MainWindow::showOperations);
    expToggle_->setFixedHeight(RAIL_BOX_HEIGHT);
    expOperations_->setFixedHeight(RAIL_BOX_HEIGHT);
    lockButton_->setFixedHeight(RAIL_BOX_HEIGHT);
    lockButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    rail->addWidget(lockButton_);
    rail->addWidget(expOperations_);
    rail->addWidget(expToggle_);
    auto *collapseShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+B")), this);
    collapseShortcut->setContext(Qt::ApplicationShortcut);
    connect(collapseShortcut, &QShortcut::activated, expToggle_, &QPushButton::click);
    expFavorites_ = new QPushButton;
    expFavorites_->setObjectName(QStringLiteral("expRailAction"));
    expFavorites_->setFixedHeight(RAIL_BOX_HEIGHT);
    expFavorites_->setAccessibleName(tr("Navigation favorites and startup page"));
    expFavorites_->setToolTip(tr("Navigation favorites and startup page") + QStringLiteral(" · Ctrl+Shift+F"));
    connect(expFavorites_, &QPushButton::clicked, this, &MainWindow::showNavigationPreferences);
    rail->insertWidget(rail->count() - 1, expFavorites_);
    theme::bindPresentation(expRail_, [this] {
        expToggle_->setIcon(experimentalui::navigationIcon(expCollapsed_ ? QStringLiteral("Expand") : QStringLiteral("Collapse")));
        expOperations_->setIcon(experimentalui::navigationIcon(QStringLiteral("Operations")));
        expFavorites_->setIcon(experimentalui::navigationIcon(QStringLiteral("Favorites")));
    });
    expSplitter_->addWidget(expRail_);

    auto *content = new QWidget;
    content->setObjectName(QStringLiteral("expContent"));
    auto *column = new QVBoxLayout(content);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    auto *top = new QFrame;
    top->setObjectName(QStringLiteral("expTopbar"));
    auto *topRow = new QHBoxLayout(top);
    topRow->setContentsMargins(theme::GAP_L, theme::GAP_XS, theme::GAP_M, theme::GAP_XS);
    topRow->setSpacing(theme::GAP_S);
    auto *titles = new QVBoxLayout;
    titles->setSpacing(0);
    expPath_ = new QLabel;
    expPath_->setObjectName(QStringLiteral("expTopPath"));
    expTitle_ = new QLabel;
    expTitle_->setObjectName(QStringLiteral("expTopTitle"));
    titles->addWidget(expPath_);
    // The title, then one muted line on what the page is for (clips first on a narrow window).
    auto *titleRow = new QHBoxLayout;
    titleRow->setSpacing(theme::GAP_M);
    titleRow->addWidget(expTitle_);
    expHint_ = new QLabel;
    expHint_->setObjectName(QStringLiteral("expTopHint"));
    expHint_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    titleRow->addWidget(expHint_, 1, Qt::AlignBottom);
    titles->addLayout(titleRow);
    topRow->addWidget(expBadge_ = new experimentalui::PageBadge, 0, Qt::AlignVCenter);
    topRow->addLayout(titles, 1);
    // What the machine is doing right now, on every page: the power profile and the
    // active scene. Read-only (same sources as the MangoHud line); a click opens the page.
    auto chip = [this, topRow](const char *page) {
        auto *c = new QPushButton;
        c->setObjectName(QStringLiteral("expChip"));
        c->setCursor(Qt::PointingHandCursor);
        c->setFocusPolicy(Qt::NoFocus);
        c->hide();
        const QString id = QString::fromLatin1(page);
        connect(c, &QPushButton::clicked, this, [this, id] { showTab(id); });
        topRow->addWidget(c);
        return c;
    };
    expProfileChip_ = chip("Home");
    expSceneChip_ = chip("Scenes");
    theme::bindPresentation(expSceneChip_, [chip=expSceneChip_] { chip->setIcon(experimentalui::navigationIcon(QStringLiteral("Scenes"))); });
    expSceneChip_->setIconSize(QSize(14, 14));
    connect(&theme::events(), &theme::ThemeEvents::themeChanged, this, [this](quint64) { refreshStatusChipTheme(); });
    connect(scenes_, &SceneEngine::finished, this, &MainWindow::syncStatusChips);
    connect(scenes_, &SceneEngine::activeSceneChanged, this, &MainWindow::syncStatusChips);
    connect(&pp::Watcher::instance(), &pp::Watcher::changed, this, &MainWindow::syncStatusChips);
    syncStatusChips();
    // A search field in looks, a button in behaviour: it opens the navigator.
    auto *find = new QPushButton;
    find->setObjectName(QStringLiteral("expSearch"));
    find->setToolTip(tr("Jump to a page or a control"));
    find->setAccessibleName(tr("Jump to a page or a control"));
    find->setCursor(Qt::PointingHandCursor);
    find->setMinimumWidth(150);  // narrow window: the field gives way before the title does
    find->setMaximumWidth(292);
    find->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *findRow = new QHBoxLayout(find);
    findRow->setContentsMargins(theme::GAP_S, 0, theme::GAP_XS, 0);
    findRow->setSpacing(theme::GAP_S);
    auto *findIcon = new QLabel;
    theme::bindPresentation(findIcon, [findIcon] { findIcon->setPixmap(experimentalui::searchIcon(theme::MUTED).pixmap(14, 14)); });
    auto *findText = new QLabel(tr("Jump to a page or a control"));
    findText->setObjectName(QStringLiteral("expSearchText"));
    findText->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // clips instead of forcing the width
    auto *findKey = new QLabel(QStringLiteral("Ctrl K"));
    findKey->setObjectName(QStringLiteral("expKeycap"));
    for (QLabel *l : {findIcon, findText, findKey}) l->setAttribute(Qt::WA_TransparentForMouseEvents);
    findRow->addWidget(findIcon);
    findRow->addWidget(findText, 1);
    findRow->addWidget(findKey, 0, Qt::AlignVCenter);
    connect(find, &QPushButton::clicked, this, &MainWindow::showQuickNavigator);
    topRow->addWidget(find, 2);
    column->addWidget(top);
    // The top bar's hairline (the profile's colour stays on the chip's dot).
    expSignal_ = new QFrame;
    expSignal_->setObjectName(QStringLiteral("expSignal"));
    expSignal_->setFixedHeight(1);
    column->addWidget(expSignal_);
    syncStatusChips();
    tabs_->tabBar()->hide();
    tabs_->setObjectName(QStringLiteral("expPageStack"));
    // A gutter around every page, so content never touches the rail or the window edge.
    auto *pageHost = new QWidget;
    auto *pageLayout = new QVBoxLayout(pageHost);
    pageLayout->setContentsMargins(theme::GAP_XS, theme::GAP_XS, theme::GAP_XS, theme::GAP_XS);  // pages add their own 8 px
    pageLayout->addWidget(tabs_);
    column->addWidget(pageHost, 1);
    expSplitter_->addWidget(content);
    expSplitter_->setStretchFactor(0, 0);
    expSplitter_->setStretchFactor(1, 1);
    connect(expSplitter_, &QSplitter::splitterMoved, this, [this](int, int) {
        if (expCollapsed_) return;
        expExpandedWidth_ = expRail_->width();
        QSettings st(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
        st.setValue(QStringLiteral("ui/rail_width"), expExpandedWidth_);
    });
    setCentralWidget(shell);

    auto *quick = new QShortcut(QKeySequence(QStringLiteral("Ctrl+K")), this);
    quick->setContext(Qt::ApplicationShortcut);
    connect(quick, &QShortcut::activated, this, &MainWindow::showQuickNavigator);
    // Ctrl+1…9: the Nth page in the rail (the rail lists only the pages this machine has).
    for (int n = 1; n <= 9; ++n) {
        auto *page = new QShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(n)), this);
        connect(page, &QShortcut::activated, this, [this, n] {
            if (n > expNavButtons_.size()) return;
            auto *button = expNavButtons_[n - 1];
            if (button->isEnabled()) button->click();
            else if (coSearchNavigationLocked_) statusBar()->showMessage(privileged::coSearchUnavailable(), 5000);
        });
    }
    QSettings widthSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    expExpandedWidth_ = qBound(0, widthSettings.value(QStringLiteral("ui/rail_width"), 0).toInt(), 480);
    rebuildExperimentalNavigation();
    // Compact automatically on small screens; manual choice persists per user.
    QSettings st(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    expUserToggled_ = st.contains(QStringLiteral("ui/rail_collapsed"));
    setExperimentalCollapsed(expUserToggled_ ? st.value(QStringLiteral("ui/rail_collapsed")).toBool() : width() < 1010);
}

void MainWindow::rebuildExperimentalNavigation() {
    if (!expNavLayout_) return;
    while (QLayoutItem *item = expNavLayout_->takeAt(0)) {
        if (QWidget *widget = item->widget()) {
            // A deferred old auto-exclusive button must not compete with the new rail.
            if (auto *button = qobject_cast<QPushButton *>(widget)) button->setAutoExclusive(false);
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    expNavButtons_.clear();
    QString previousGroup;
    const auto groupFor = [](const QString &id) -> QString {
        if (id == QLatin1String("Home") || id == QLatin1String("Health")) return QStringLiteral("MONITOR");
        if (id == QLatin1String("Ryzen Curve") || id == QLatin1String("Intel Undervolt") ||
            id == QLatin1String("NVIDIA Curve") || id == QLatin1String("AMD GPU") ||
            id == QLatin1String("Firmware")) return QStringLiteral("TUNING");
        return QStringLiteral("WORKSPACE");
    };
    for (int i = 0; i < tabs_->count(); ++i) {
        const QString id = tabs_->tabBar()->tabData(i).toString();
        const QString group = groupFor(id);
        if (group != previousGroup) {
            auto *heading = new QLabel(tr(group.toUtf8().constData()));  // same catalogue entries as the top bar's path
            heading->setObjectName(QStringLiteral("expNavHeading"));
            heading->setVisible(!expCollapsed_);
            expNavLayout_->addWidget(heading);
            previousGroup = group;
        }
        QString label = tabs_->tabText(i);
        if (id == QLatin1String("Home")) label = tr("Overview");
        if (id == QLatin1String("Health")) label = tr("Health");
        if (id == QLatin1String("Optimizations")) label = tr("Optimize");
        const QString code = id == QLatin1String("Home") ? QStringLiteral("HM") :
            id == QLatin1String("Health") ? QStringLiteral("HL") :
            id == QLatin1String("Ryzen Curve") ? QStringLiteral("CPU") :
            id == QLatin1String("Intel Undervolt") ? QStringLiteral("CPU") :
            id == QLatin1String("NVIDIA Curve") ? QStringLiteral("NV") :
            id == QLatin1String("AMD GPU") ? QStringLiteral("GPU") :
            id == QLatin1String("Optimizations") ? QStringLiteral("OPT") :
            id == QLatin1String("Scenes") ? QStringLiteral("SC") :
            id == QLatin1String("Lighting") ? QStringLiteral("RGB") : QStringLiteral("FW");
        auto *button = new experimentalui::NavButton;
        button->setObjectName(QStringLiteral("expNavButton"));
        button->setCheckable(true);
        button->setAutoExclusive(true);
        button->setProperty("navLabel", label);
        button->setProperty("navCode", code);
        button->setProperty("pageId", id);
        theme::bindPresentation(button, [button,id] { button->setIcon(experimentalui::navigationIcon(id)); });
        button->setText(expCollapsed_ ? QString() : label);
        const int position = expNavButtons_.size() + 1;
        button->setToolTip(position <= 9 ? QStringLiteral("%1  ·  Ctrl+%2").arg(label).arg(position) : label);
        button->setEnabled(tabs_->isTabEnabled(i));
        button->setCursor(Qt::PointingHandCursor);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        button->setMinimumHeight(std::max(32, button->fontMetrics().height() + theme::GAP_S));
        button->setAccessibleName(label);
        QWidget *page = tabs_->widget(i);
        connect(button, &QPushButton::clicked, this, [this, page] {
            const int index = tabs_->indexOf(page);
            if (index >= 0 && tabs_->isTabEnabled(index)) tabs_->setCurrentIndex(index);
        });
        expNavLayout_->addWidget(button);
        expNavButtons_.append(button);
    }
    expNavLayout_->addStretch(1);
    setExperimentalCollapsed(expCollapsed_);
    syncExperimentalNavigation();
}

void MainWindow::setExperimentalCollapsed(bool collapsed) {
    if (!expRail_) return;
    expCollapsed_ = collapsed;
    int expandedWidth = 154;
    for (const auto *button : std::as_const(expNavButtons_))
        expandedWidth = std::max(expandedWidth, button->fontMetrics().horizontalAdvance(button->property("navLabel").toString()) + 54);
    if (collapsed) {
        expRail_->setFixedWidth(60);
    } else {
        const int maximum = std::max(480, expandedWidth);
        expRail_->setMaximumWidth(maximum);
        expRail_->setMinimumWidth(expandedWidth);
        const int desired = qBound(expandedWidth, expExpandedWidth_, maximum);
        expSplitter_->setSizes({desired, std::max(1, width() - desired)});
    }
    expSplitter_->setHandleWidth(collapsed ? 1 : 6);
    expSplitter_->handle(1)->setEnabled(!collapsed);
    expBrandLabel_->setVisible(!collapsed);
    lockButton_->setToolButtonStyle(collapsed ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
    lockButton_->setProperty("collapsed", collapsed);
    lockButton_->style()->unpolish(lockButton_);
    lockButton_->style()->polish(lockButton_);
    const QSize iconSize = collapsed ? QSize(24, 24) : QSize(20, 20);
    lockButton_->setFixedHeight(collapsed ? 36 : RAIL_BOX_HEIGHT);
    lockButton_->setIconSize(collapsed ? iconSize : QSize(22, 22));
    expToggle_->setText(collapsed ? QString() : tr("Hide labels"));
    expToggle_->setAccessibleName(collapsed ? tr("Expand navigation") : tr("Hide labels"));
    expOperations_->setText(collapsed ? QString() : tr("Operations"));
    expFavorites_->setText(collapsed ? QString() : tr("Favorites"));
    expToggle_->setIcon(experimentalui::navigationIcon(collapsed ? QStringLiteral("Expand") : QStringLiteral("Collapse")));
    for (QPushButton *box : {expToggle_, expOperations_, expFavorites_}) {
        box->setFixedHeight(collapsed ? 36 : RAIL_BOX_HEIGHT);
        box->setIconSize(iconSize);
        box->setProperty("collapsed", collapsed);
        box->style()->unpolish(box);
        box->style()->polish(box);
    }
    for (auto *button : std::as_const(expNavButtons_)) {
        button->setMinimumHeight(std::max(collapsed ? 36 : 32, button->fontMetrics().height() + theme::GAP_S));
        button->setIconSize(iconSize);
        button->setText(collapsed ? QString() : button->property("navLabel").toString());
        button->setProperty("collapsed", collapsed);
        button->style()->unpolish(button);
        button->style()->polish(button);
    }
    for (QLabel *heading : expRail_->findChildren<QLabel *>(QStringLiteral("expNavHeading")))
        heading->setVisible(!collapsed);
    for (QLabel *version : expRail_->findChildren<QLabel *>(QStringLiteral("expBrandVersion")))
        version->setVisible(!collapsed);
    expRail_->setSizePolicy(collapsed ? QSizePolicy::Ignored : QSizePolicy::Preferred, QSizePolicy::Expanding);
    expRail_->layout()->setSizeConstraint(collapsed ? QLayout::SetNoConstraint : QLayout::SetDefaultConstraint);
    expRail_->layout()->invalidate();
    if (collapsed) {
        expRail_->setFixedWidth(60);
        expSplitter_->setSizes({60, std::max(1, expSplitter_->width() - 61)});
    }
    if (expUserToggled_) {
        QSettings st(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
        st.setValue(QStringLiteral("ui/rail_collapsed"), collapsed);
    }
}

void MainWindow::showNavigationPreferences() {
    struct Target { QString id, label, healthTarget, pageId{}, controlId{}, settingKey{}; };
    QList<Target> targets;
    QSet<QString> availablePages, availableHealth;
    for (int i = 0; i < tabs_->count(); ++i) {
        const QString id = tabs_->tabBar()->tabData(i).toString();
        if (!tabs_->isTabEnabled(i)) continue;
        if (!id.isEmpty()) {
            availablePages.insert(id);
            targets.append(Target{QStringLiteral("page/") + id, tabs_->tabText(i), {}});
        }
        if (tabs_->widget(i) == health_) {
            for (const auto &entry : health_->navigationEntries()) {
                availableHealth.insert(entry.target);
                targets.append(Target{QStringLiteral("health/") + entry.target, tr("Health") + QStringLiteral(" / ") + entry.label, entry.target});
            }
        }
    }
    QSettings st(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    const QString key = QStringLiteral("ui/navigation_favorites_v1");
    QStringList favorites = st.value(key).toStringList();
    favorites.removeDuplicates();
    QSet<QString> knownSettings;
    // Resolve explicitly pinned metadata without constructing a lazy page. A
    // temporarily unavailable device/control is retained, not silently unpinned.
    for (const auto &id : std::as_const(favorites)) {
        if (id.startsWith(QLatin1String("setting/"))) {
            for (const auto &entry : tuningnavigation::entries) {
                const auto k = QString::fromLatin1(entry.key);
                if (id.mid(8) != k) continue;
                knownSettings.insert(k);
                const auto home = QString::fromLatin1(entry.home);
                const auto label = QCoreApplication::translate("OptimizationLabels",entry.label);
                const auto healthTarget = home.isEmpty() ? QString() : QStringLiteral("tool:") + home.left(1).toUpper() + home.mid(1) + QStringLiteral(" tuning");
                if (healthTarget.isEmpty() ? availablePages.contains(QStringLiteral("Optimizations")) : availableHealth.contains(healthTarget))
                    targets.append(Target{id, tr("Optimizations") + QStringLiteral(" / ") + label, healthTarget, QStringLiteral("Optimizations"), {}, k});
                break;
            }
        } else if (id.startsWith(QLatin1String("control/"))) {
            const auto path = id.mid(8); const auto slash = path.indexOf(QLatin1Char('/'));
            if (slash <= 0) continue;
            const auto pageId = path.left(slash), control = path.mid(slash+1);
            for (int i=0;i<tabs_->count();++i) {
                if (!tabs_->isTabEnabled(i) || tabs_->tabBar()->tabData(i).toString()!=pageId) continue;
                for (const auto &entry : navigationtargets::entries(tabs_->widget(i))) if (entry.id==control)
                    targets.append(Target{id,tabs_->tabText(i)+QStringLiteral(" / ")+QCoreApplication::translate("NavigationTargets",entry.title.toUtf8().constData()),{},pageId,control,{}});
                // The fixed AMD catalog is metadata only, not proof of support.
                if (pageId==QLatin1String("AMD GPU") && !navigationtargets::resolve(tabs_->widget(i),control)) {
                    for (const auto &entry : navigationtargets::amdEntries) if (control==QLatin1String(entry.id))
                        targets.append(Target{id,tabs_->tabText(i)+QStringLiteral(" / ")+QCoreApplication::translate("NavigationTargets",entry.title),{},pageId,control,{}});
                }
            }
        }
    }
    QSet<QString> valid;
    for (const auto &target : targets) valid.insert(target.id);
    // Unknown dynamic controls under known pages may simply not be discovered yet.
    // Never prune favorites just because a menu was opened.
    const auto knownFavorite = [&](const QString &id) {
        if (id.startsWith(QLatin1String("page/"))) return navigationPageIds().contains(id.mid(5));
        if (id.startsWith(QLatin1String("setting/"))) return knownSettings.contains(id.mid(8));
        if (id.startsWith(QLatin1String("health/page:"))) return !toolcatalog::pageKeywords(id.mid(12)).isEmpty();
        if (id.startsWith(QLatin1String("health/tool:"))) return !toolcatalog::tool(id.mid(12)).keywords.isEmpty();
        if (id.startsWith(QLatin1String("control/"))) {
            const auto slash = id.indexOf(QLatin1Char('/'), 8);
            return slash > 8 && slash + 1 < id.size() && navigationPageIds().contains(id.mid(8, slash - 8));
        }
        return false;
    };
    QMenu menu(this);
    menu.setObjectName(QStringLiteral("navigationFavoritesMenu"));
    if (favorites.isEmpty()) menu.addAction(tr("No navigation favorites"))->setEnabled(false);
    for (const auto &id : std::as_const(favorites)) if (!valid.contains(id)) {
        const QString label = knownFavorite(id) ? tr("Unavailable favorite: %1") : tr("Unrecognized favorite (possibly obsolete): %1");
        menu.addAction(label.arg(id))->setEnabled(false);
    }
    for (const auto &target : targets) {
        if (!favorites.contains(target.id)) continue;
        connect(menu.addAction(target.label), &QAction::triggered, this, [this, target] {
            if (!target.controlId.isEmpty()) {
                for (int i=0;i<tabs_->count();++i) if (tabs_->isTabEnabled(i) && tabs_->tabBar()->tabData(i).toString()==target.pageId) {
                    tabs_->setCurrentIndex(i);
                    if (!navigationtargets::reveal(tabs_->widget(i),target.controlId)) uinavigator::showUnavailable(this);
                    return;
                }
            } else if (!target.healthTarget.isEmpty()) {
                const int index = tabs_->indexOf(health_);
                if (index >= 0 && tabs_->isTabEnabled(index)) {
                    tabs_->setCurrentIndex(index);
                    if (health_->openNavigationTarget(target.healthTarget)) {
                        if (!target.settingKey.isEmpty() && optimize_) optimize_->navigateSetting(target.settingKey);
                        return;
                    }
                }
            } else if (!target.settingKey.isEmpty()) {
                const int index = tabs_->indexOf(optimize_);
                if (index>=0 && tabs_->isTabEnabled(index)) { tabs_->setCurrentIndex(index); optimize_->navigateSetting(target.settingKey); return; }
            } else {
                for (int i = 0; i < tabs_->count(); ++i)
                    if (tabs_->isTabEnabled(i) && tabs_->tabBar()->tabData(i).toString() == target.id.mid(5)) { tabs_->setCurrentIndex(i); return; }
            }
            uinavigator::showUnavailable(this);
        });
    }
    auto *edit = menu.addMenu(tr("Manage navigation favorites"));
    for (const auto &id : std::as_const(favorites)) if (!valid.contains(id)) {
        auto *remove = edit->addAction(tr("Remove unavailable favorite: %1").arg(id));
        connect(remove,&QAction::triggered,&menu,[&,id]{ favorites.removeAll(id); st.setValue(key,favorites); });
    }
    for (const auto &target : targets) {
        auto *action = edit->addAction(target.label);
        action->setCheckable(true); action->setChecked(favorites.contains(target.id));
        connect(action, &QAction::toggled, &menu, [&, id = target.id](bool on) {
            if (on && !favorites.contains(id)) favorites.append(id);
            if (!on) favorites.removeAll(id);
            st.setValue(key, favorites);
        });
    }
    auto *startup = menu.addMenu(tr("Startup page"));
    const QString prefix = theme::experimentalEnabled() ? QStringLiteral("ui/experimental/") : QStringLiteral("ui/classic/");
    const QString defaultMode = theme::experimentalEnabled() && st.value(QStringLiteral("ui/restore_last_page"), true).toBool() ? QStringLiteral("last") : QStringLiteral("Home");
    const QString selected = st.value(prefix + QStringLiteral("startup"), defaultMode).toString();
    auto addStartup = [&](const QString &id, const QString &label) {
        auto *action = startup->addAction(label); action->setCheckable(true); action->setChecked(id == selected);
        connect(action, &QAction::triggered, &menu, [&, id] { st.setValue(prefix + QStringLiteral("startup"), id); });
    };
    addStartup(QStringLiteral("last"), tr("Restore last page"));
    for (const auto &target : targets) if (target.id.startsWith(QLatin1String("page/"))) addStartup(target.id.mid(5), target.label);
    menu.exec(QCursor::pos());
}

void MainWindow::syncExperimentalNavigation() {
    if (!expTitle_) return;
    const int i = tabs_->currentIndex();
    if (i < 0 || i >= tabs_->count()) return;
    const QString id = tabs_->tabBar()->tabData(i).toString();
    QString label = tabs_->tabText(i);
    if (id == QLatin1String("Home")) label = tr("Overview");
    if (id == QLatin1String("Health")) label = tr("Health Center");
    expTitle_->setText(label);
    expBadge_->setPage(id);
    const QString group = id == QLatin1String("Home") || id == QLatin1String("Health") ? tr("MONITOR") :
        id == QLatin1String("Ryzen Curve") || id == QLatin1String("Intel Undervolt") ||
        id == QLatin1String("NVIDIA Curve") || id == QLatin1String("AMD GPU") ||
        id == QLatin1String("Firmware") ? tr("TUNING") : tr("WORKSPACE");
    expPath_->setText(QStringLiteral("CENTURION  /  ") + group);
    static const QHash<QString, const char *> hints{
        {QStringLiteral("Home"), QT_TR_NOOP("Power profile, device switches, fans and live sensors")},
        {QStringLiteral("Health"), QT_TR_NOOP("Diagnostics, logs, sleep, network protection and backups")},
        {QStringLiteral("Ryzen Curve"), QT_TR_NOOP("Per-core Curve Optimizer for the CPU")},
        {QStringLiteral("Intel Undervolt"), QT_TR_NOOP("CPU voltage offsets, power and current limits")},
        {QStringLiteral("NVIDIA Curve"), QT_TR_NOOP("Voltage/frequency curve, clock offsets and memory lock")},
        {QStringLiteral("AMD GPU"), QT_TR_NOOP("Overdrive clocks, voltage, power limit and fan curve")},
        {QStringLiteral("Firmware"), QT_TR_NOOP("CPU and GPU power limits kept by the firmware")},
        {QStringLiteral("Optimizations"), QT_TR_NOOP("System tuning knobs, presets and Autotune")},
        {QStringLiteral("Scenes"), QT_TR_NOOP("One name for the whole machine, switched in one click")},
        {QStringLiteral("Lighting"), QT_TR_NOOP("Keyboard RGB effects, colours and brightness")}};
    const char *hint = hints.value(id);
    expHint_->setText(hint ? tr(hint) : QString());
    for (auto *button : std::as_const(expNavButtons_))
        button->setChecked(button->property("pageId").toString() == id);
}

void MainWindow::syncStatusChips() {
    if (!expProfileChip_) return;
    const QString profile = pp::Watcher::instance().current().value_or(QString());
    expProfileChip_->setVisible(!profile.isEmpty());
    if (!profile.isEmpty()) {
        expProfileChip_->setText(HomeTab::profileLabel(profile));
        expProfileChip_->setIconSize(QSize(10, 10));
    }
    expProfileChip_->setProperty("profileId", profile);
    refreshStatusChipTheme();
    const QString scene = scenes::activeScene();
    expSceneChip_->setVisible(!scene.isEmpty());
    expSceneChip_->setText(QString(scene).replace(QLatin1Char('&'), QLatin1String("&&")));  // no mnemonic
}

void MainWindow::refreshStatusChipTheme() {
    if (!expProfileChip_) return;
    const QString profile = expProfileChip_->property("profileId").toString();
    if (!profile.isEmpty()) expProfileChip_->setIcon(experimentalui::dotIcon(QColor(theme::profileAccent(profile))));
}

QStringList MainWindow::activeOperations() const {
    return privileged::activeOperations() + activeGuiOperations();
}

QStringList MainWindow::activeGuiOperations() const {
    QStringList out;
    if (safeModeRunning_) out << tr("Safe mode");
    if (scenes_->operationActive()) out << tr("Scene apply");
    if (home_->operationActive()) out << tr("Device controls");
    if (optimize_->busy()) out << tr("Optimization operation");
    if (ryzen_ && ryzen_->operationActive()) out << tr("Ryzen Curve");
    if (intel_ && intel_->operationActive()) out << tr("Intel Undervolt");
    if (nvidia_ && nvidia_->busy()) out << tr("NVIDIA Curve");
    if (amdgpu_ && amdgpu_->operationActive()) out << tr("AMD GPU");
    if (fwattr_ && fwattr_->operationActive()) out << tr("Firmware");
    if (lighting_ && lighting_->operationActive()) out << tr("Lighting");
    if (health_->backup() && health_->backup()->operationActive()) out << tr("Backup / restore");
    if (health_->cooling() && health_->cooling()->operationActive()) out << tr("Cooling test");
    for (auto *trial : findChildren<TrialBar *>()) if (trial->running()) out << tr("Curve trial");
    for (auto *box : findChildren<CpuStressBox *>()) if (box->operationActive()) out << tr("CPU stress test");
    for (auto *box : findChildren<GpuStressBox *>()) if (box->operationActive()) out << tr("GPU stress test");
    for (auto *box : findChildren<MemTestBox *>()) if (box->operationActive()) out << tr("Memory test");
    for (auto *box : findChildren<CoSearchDialog *>()) if (box->operationActive()) out << tr("CO Search");
    out.removeDuplicates();
    return out;
}

bool MainWindow::prepareForSignalExit() {
    bool ready = true;
    for (auto *dialog : findChildren<CoSearchDialog *>()) {
        if (!dialog->prepareForShutdown()) ready = false;
    }
    return ready;
}

bool MainWindow::canQuit() {
    const auto active = activeOperations();
    if (!active.isEmpty()) {
        QMessageBox::information(this, tr("Exit deferred"), tr("Finish the active operations before exiting Centurion.") + QStringLiteral("\n\n") + active.join(QLatin1Char('\n')));
        return false;
    }
    QStringList unsaved;
    for (const auto *page : findChildren<ScenesTab *>()) if (page->hasUnappliedChanges()) unsaved << tr("Scenes");
    if (lighting_ && lighting_->hasUnappliedChanges()) unsaved << tr("Lighting");
    if (unsaved.isEmpty()) return confirmStopMeasurements();
    const bool discard = QMessageBox::question(this, tr("Unsaved changes"),
        tr("Leaving Centurion will discard unsaved changes on these pages:") + QStringLiteral("\n\n") + unsaved.join(QLatin1Char('\n')),
        QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Discard;
    return discard && activeOperations().isEmpty() && confirmStopMeasurements();
}

bool MainWindow::confirmStopMeasurements() {
    const auto running = runningMeasurements(this);
    // At the end of the session nobody is there to answer.
    if (running.isEmpty() || qApp->isSavingSession()) return true;
    if (isMinimized()) showNormal();
    QMessageBox box(QMessageBox::Question, tr("Measurements are running"),
        tr("These live measurements are still running:") + QStringLiteral("\n\n• ") + running.join(QStringLiteral("\n• ")) +
        QStringLiteral("\n\n") + tr("Closing Centurion stops them. To keep them running, minimize the window instead."),
        QMessageBox::NoButton, this);
    box.setObjectName(QStringLiteral("runningMeasurements"));
    auto *stop = box.addButton(tr("Stop and close"), QMessageBox::AcceptRole);
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    box.exec();
    if (box.clickedButton() != stop) return false;
    stopMeasurements(this);
    return true;
}

void MainWindow::sampleOperations() {
    const auto now = activeGuiOperations();
    if (now == observedOperations_) return;
    const auto time = QDateTime::currentDateTime().toString(Qt::ISODate);
    for (const auto &name : now) if (!observedOperations_.contains(name))
        operationHistory_ << tr("%1 · Observed active: %2").arg(time, name);
    for (const auto &name : observedOperations_) if (!now.contains(name))
        operationHistory_ << tr("%1 · No longer observed: %2 (outcome unknown)").arg(time, name);
    observedOperations_ = now;
    while (operationHistory_.size() > 200) operationHistory_.removeFirst();
    Q_EMIT operationHistoryChanged();
}

void MainWindow::showOperations() {
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("activeOperations"));
    dialog.setWindowTitle(tr("Active operations"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *note = new QLabel(tr("Includes actual privileged helper lifetimes and existing GUI operation states; external jobs may not appear here."));
    note->setWordWrap(true);
    layout->addWidget(note);
    auto *status = new QLabel;
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status, 1);
    auto *history = new QPlainTextEdit; history->setReadOnly(true);
    layout->addWidget(new QLabel(tr("Observed transitions, scene events and actual helper exits (not independent verification)")));
    layout->addWidget(history, 2);
    auto refresh = [this, status, history] {
        const auto text = (operationHistory_ + privileged::operationHistory()).join(QLatin1Char('\n'));
        if (history->toPlainText() != text) history->setPlainText(text);
        const QStringList active = activeOperations();
        status->setText(active.isEmpty() ? tr("No tracked operation is active.") : active.join(QLatin1Char('\n')));
    };
    connect(this, &MainWindow::operationHistoryChanged, &dialog, refresh, Qt::QueuedConnection);
    refresh();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(400, 250);
    dialog.exec();
}

void MainWindow::stepPageHistory(int delta) {
    const int next = pageHistoryPos_ + delta;
    if (next < 0 || next >= pageHistory_.size()) return;
    const int index = tabs_->indexOf(pageHistory_.at(next));
    if (index < 0) return;
    if (!tabs_->isTabEnabled(index)) {
        if (coSearchNavigationLocked_) statusBar()->showMessage(privileged::coSearchUnavailable(), 5000);
        return;
    }
    replayingPageHistory_ = true;
    pageHistoryPos_ = next;
    tabs_->setCurrentIndex(index);
    replayingPageHistory_ = false;
}

void MainWindow::showQuickNavigator() { uinavigator::open(tabs_, this); }

void MainWindow::placeHeaderControls() {
    if (!sectionsButton_) return;
    sectionsButton_->adjustSize();
    sectionsButton_->move(std::max(0, tabs_->width() - sectionsButton_->width() - 13),
                           std::max(0, (tabs_->tabBar()->height() - sectionsButton_->height()) / 2));
    sectionsButton_->raise();
}

// The selector rail hugs its keys: document mode would stretch the tab bar (and
// so the rail painted behind it) across the whole window. Text tabs size
// themselves. The style sheet shifts the bar right by the brand inset without
// shortening it, so a narrow window is capped here too: the bar then ends at
// the window edge and shows its scroll buttons instead of running off-screen.
void MainWindow::fitTabs() {
    if (!tabs_ || theme::experimentalEnabled()) return;
    QTabBar *bar = tabs_->tabBar();
    const int room = tabs_->width() - theme::brandInset() - (sectionsButton_ ? 148 : 8);
    const int w = std::max(120, std::min(bar->sizeHint().width(), room));
    if (w != tabW_) { tabW_ = w; bar->setMaximumWidth(w); }
}

void MainWindow::resizeEvent(QResizeEvent *e) {
    QMainWindow::resizeEvent(e);
    fitTabs();
    placeHeaderControls();
    if (expRail_ && !expUserToggled_ && expCollapsed_ != (width() < 1010)) setExperimentalCollapsed(width() < 1010);
    if (expBadge_) expBadge_->setVisible(width() >= 1010);  // a narrow top bar needs the width for the words
    // Parts that arrange themselves by their size ask their parents for a new layout. Answered now and not after the
    // next frame, no half-arranged frame is drawn while the window is dragged. One call answers what is asked so far;
    // each answer can make the next parent ask, so this repeats for as many levels as a page has.
    if (isVisible()) for (int level = 0; level < 16; ++level) QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
}

void MainWindow::showEvent(QShowEvent *e) {
    QMainWindow::showEvent(e);
    fitTabs();
    // Centred on the tab band (its height is known once the style has polished it).
    if (mark_) {
        mark_->adjustSize();
        mark_->move(theme::BRAND_X, std::max(0, (tabs_->tabBar()->height() - mark_->height()) / 2));
        mark_->raise();
    }
    placeHeaderControls();
    // First time the window opens (not the tray-only start): the setup wizard, once per user.
    if (!wizardChecked_) {
        wizardChecked_ = true;
        approvalListPending_ = whatsnew::approvalReviewPending();
        updateNotesPending_ = whatsnew::pending();
        QTimer::singleShot(0, this, [this] { FirstRunWizard::maybeShow(this); showUpdateNotes(); });
    }
}

void MainWindow::checkPresetApprovals() {
    if (approvalsChecking_) {
        approvalRecheckQueued_ = true;
        return;
    }
    approvalsChecking_ = true;
    approvalsRead_ = false;
    optimize_->setPresetApprovalCheck(true, false);
    presetapprovals::check(this, [this](presetapprovals::CheckResult result) {
        approvalsChecking_ = false;
        if (approvalRecheckQueued_) {
            approvalRecheckQueued_ = false;
            checkPresetApprovals();
            return;
        }
        approvalsRead_ = result != presetapprovals::CheckResult::Failed;  // one unreadable copy is an entry of the list
        optimize_->setPresetApprovalCheck(false, result == presetapprovals::CheckResult::Complete);
        showUpdateNotes();
    });
}

void MainWindow::showUpdateNotes() {
    if (!isVisible()) return;
    if (updateNotesPending_) {
        whatsnew::show(this, true, [this] { showApprovalList(false); });
        updateNotesPending_ = false;
    }
    if (approvalListPending_ && approvalsRead_) {
        showApprovalList(true);
        whatsnew::approvalReviewShown();
        approvalListPending_ = false;
    }
}

void MainWindow::showApprovalList(bool onlyIfWaiting) {
    presetapprovals::Actions actions;
    actions.collect = [this](auto done) { collectApprovals(std::move(done)); };
    actions.openPage = [this](const QString &page) { showTab(page); };
    actions.approve = [this](QWidget *window, const QStringList &names, auto done) { optimize_->approveWaiting(window, names, std::move(done)); };
    presetapprovals::showList(this, actions, onlyIfWaiting);
}

void MainWindow::collectApprovals(std::function<void(const presetapprovals::Report &)> done) {
    presetapprovals::check(this, [this, done = std::move(done)](presetapprovals::CheckResult result) {
        using presetapprovals::Waiting;
        presetapprovals::Report report;
        if (!approvalsChecking_) optimize_->setPresetApprovalCheck(false, result == presetapprovals::CheckResult::Complete);
        if (result == presetapprovals::CheckResult::Failed)
            report.notes << tr("The approved copies of the presets could not be checked.");
        struct Asked { QString scene; scenes::ApprovalRequest request; };
        QList<Asked> asked;
        QJsonArray payloads;
        QMap<QString, QStringList> sceneUse;
        const auto attributes = FwattrTab::discover();
        for (const auto &name : scenes::names()) {
            const auto saved = scenes::load(name);
            const auto scene = saved ? scenes::resolve(*saved) : std::nullopt;
            if (!scene) { report.notes << tr("Scene %1 could not be read.").arg(name); continue; }
            if (scene->tuning.kind == scenes::Choice::Profile) sceneUse[scene->tuning.name] << name;
            for (const auto &request : scenes_->approvalRequests(*scene, attributes)) {
                asked.append({name, request});
                payloads.append(request.payload);
            }
        }
        report.waiting = optimize_->waitingApprovals(sceneUse);
        if (asked.isEmpty()) { done(report); return; }
        // Root keeps these approvals as digests only it can read: it answers yes or no for each exact request.
        privileged::run(privileged::helperPath(QStringLiteral("tune-profile-helper")),
                        QJsonObject{{"op", "scene_approvals"}, {"payloads", payloads}}, this,
                        [report, asked, done](const privileged::Result &r) mutable {
            const auto approved = r.json.value("approved").toArray();
            if (!r.ok() || approved.size() != asked.size()) {
                report.notes << tr("The approvals of the scenes could not be checked: %1").arg(r.message());
                done(report);
                return;
            }
            if (!r.json.value("pin_set").toBool()) report.notes << tr("No unlock PIN is set yet. Set one with the lock button at the top first.");
            // One row per scene, and one for each trial, which is approved elsewhere.
            QStringList order;
            QMap<QString, QStringList> steps;
            QList<Waiting> trials;
            for (qsizetype i = 0; i < asked.size(); ++i) {
                if (approved.at(i).toBool()) continue;
                const auto &[scene, request] = asked.at(i);
                if (request.tested) {
                    const auto params = request.payload.value("params").toObject();
                    trials.append({Waiting::CpuTrial, scene, tr("Not tested and approved for the power mode %1: %2")
                        .arg(HomeTab::profileLabel(params.value("mode").toString()), params.value("target").toObject().keys().join(QStringLiteral(", "))),
                        tr("Scene %1").arg(scene)});
                    continue;
                }
                if (!order.contains(scene)) order << scene;
                const auto label = scenes::stepLabel(request.step);
                if (!steps[scene].contains(label)) steps[scene] << label;
            }
            for (const auto &scene : order)
                report.waiting.append({Waiting::Scene, scene, tr("Not approved with these values: %1").arg(steps.value(scene).join(QStringLiteral(", "))), {}});
            report.waiting += trials;
            done(report);
        });
    });
}

void MainWindow::runSafeMode() {
    if (safeModeRunning_) return;
    if (privileged::coSearchActive()) {
        safeModePending_ = true;
        for (auto *dialog : findChildren<CoSearchDialog *>()) dialog->stopForSafeMode();
        return;
    }
    safeModePending_ = false;
    safeModeRunning_ = true;
    operations::notifyChanged();
    home_->setAllFansAuto();
    const QString tool = QStandardPaths::findExecutable(QStringLiteral("centurion-safe-mode"));
    auto *p = new QProcess(this);
    consolelog::watch(p);
    p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus st) {
        safeModeRunning_ = false;
        operations::notifyChanged();
        p->deleteLater();
        Q_EMIT safeModeFinished(st == QProcess::NormalExit && code == 0, QString::fromUtf8(p->readAll()).trimmed());
    });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        safeModeRunning_ = false;
        operations::notifyChanged();
        p->deleteLater();
        Q_EMIT safeModeFinished(false, QStringLiteral("centurion-safe-mode not found"));
    });
    p->start(tool.isEmpty() ? QStringLiteral("/usr/bin/centurion-safe-mode") : tool, {});
}

bool MainWindow::coSearchConflictingOperation() const {
    if (safeModeRunning_ || safeModePending_ || scenes_->operationActive() || optimize_->busy()
        || health_->backup()->operationActive() || health_->cooling()->operationActive()
        || (ryzen_ && (ryzen_->operationActive() || ryzen_->trialActive())))
        return true;
    for (auto *box : findChildren<CpuStressBox *>())
        if (box->operationActive()) return true;
    for (auto *page : findChildren<TestingPage *>())
        if (page->operationActive()) return true;
    for (auto *process : findChildren<QProcess *>(QStringLiteral("firmwareUpdateProcess")))
        if (process->state() != QProcess::NotRunning) return true;
    return false;
}

void MainWindow::refreshCoSearchLock() {
    const bool searching = privileged::coSearchActive();
    if (coSearchNavigationLocked_ != searching) {
        coSearchNavigationLocked_ = searching;
        for (int i = 0; i < tabs_->count(); ++i) {
            const auto id = tabs_->tabBar()->tabData(i).toString();
            if (id != QLatin1String("Scenes") && id != QLatin1String("Optimizations")) continue;
            tabs_->setTabEnabled(i, !searching);
            tabs_->setTabToolTip(i, searching ? privileged::coSearchUnavailable() : QString());
        }
        for (int i = 0; i < expNavButtons_.size(); ++i) {
            auto *button = expNavButtons_[i];
            const auto id = button->property("pageId").toString();
            if (id != QLatin1String("Scenes") && id != QLatin1String("Optimizations")) continue;
            button->setEnabled(!searching);
            button->setToolTip(searching ? privileged::coSearchUnavailable()
                : QStringLiteral("%1  ·  Ctrl+%2").arg(button->property("navLabel").toString()).arg(i + 1));
        }
    }
    if (!searching && safeModePending_) QTimer::singleShot(0, this, [this] {
        if (safeModePending_) runSafeMode();
    });
}

void MainWindow::updateOverlay() {
    mangohud::updateOverlayFile(mangohud::overlayLine(scenes::activeScene(),
                                                      HomeTab::profileLabel(pp::Watcher::instance().current().value_or(QString()), false)));
}

bool MainWindow::viewingScenes() const {
    return isVisible() && !isMinimized() && isActiveWindow()
        && tabs_->tabBar()->tabData(tabs_->currentIndex()).toString() == QLatin1String("Scenes");
}

void MainWindow::showTab(const QString &label) {
    for (int i = 0; i < tabs_->count(); ++i) {
        // HealthPage sends canonical English names, not the new short caption.
        if (tabs_->tabBar()->tabData(i).toString() == label ||
            tabs_->tabText(i) == tr(label.toUtf8().constData())) {
            if (!tabs_->isTabEnabled(i)) {
                if (coSearchNavigationLocked_) statusBar()->showMessage(privileged::coSearchUnavailable(), 5000);
                break;
            }
            tabs_->setCurrentIndex(i);
            break;
        }
    }
    reveal();
}

void MainWindow::reveal() {
    setWindowState(windowState() & ~Qt::WindowMinimized);
    show();
    raise();
    activateWindow();
}

void MainWindow::hideEvent(QHideEvent *e) {
    if (!isMinimized()) QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui")).setValue(QStringLiteral("ui/window_geometry"), saveGeometry());
    if (!isMinimized()) {
        unlock::Manager::instance().lock(true);
        if (lightingAccess_) lightingAccess_->release();
    }
    QMainWindow::hideEvent(e);
    QTimer::singleShot(2000, this, [this] { if (!isVisible()) trimHeap(); });
}

void MainWindow::closeEvent(QCloseEvent *e) {
    if (!isMinimized()) QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui")).setValue(QStringLiteral("ui/window_geometry"), saveGeometry());
    if (hideOnClose_ && !forceQuit_) {
        if (!confirmStopMeasurements()) { e->ignore(); return; }
        unlock::Manager::instance().lock(true);
        if (lightingAccess_) lightingAccess_->release();
        e->ignore();
        hide();
        return;
    }
    if (!canQuit()) { e->ignore(); return; }
    unlock::Manager::instance().lock(true);
    if (lightingAccess_) lightingAccess_->release();
    QMainWindow::closeEvent(e);
}
