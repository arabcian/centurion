#include "operationevents.h"
#include "consolelog.h"
#include "guisettings.h"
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
#include "shell.h"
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
#include "crashlog.h"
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

namespace {
/// The style moves the Classic tab strip to the right of the brand without making it shorter, so its end lay under the
/// lock key. Here the strip ends before the key, and the key's corner is as high as the strip.
class ClassicStrip final : public QObject {
public:
    ClassicStrip(QTabWidget *tabs, QWidget *corner) : QObject(tabs), tabs_(tabs), corner_(corner) { for (QWidget *w : {static_cast<QWidget *>(tabs), corner}) w->installEventFilter(this); }
protected:
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Resize || e->type() == QEvent::Move || e->type() == QEvent::Show || e->type() == QEvent::LayoutRequest) {
            const int high = tabs_->tabBar()->sizeHint().height();
            if (corner_->minimumHeight() != high) corner_->setFixedHeight(high);
            if (corner_->y() != tabs_->tabBar()->y()) corner_->move(corner_->x(), tabs_->tabBar()->y());  // the style would hang it lower
            tabs_->tabBar()->setMaximumWidth(std::max(200, tabs_->width() - tabs_->tabBar()->x() - corner_->sizeHint().width() - theme::GAP_S));
        }
        return false;
    }
private:
    QTabWidget *tabs_;
    QWidget *corner_;
};
}  // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
    perfprobe::HealthSpan windowPerf("mainwindow_ctor_body");
    setWindowTitle("Centurion");
    theme::bindPresentation(this, [this] { setWindowIcon(appIcon()); });
    // A compact, independent shell in experimental mode. The old shell remains
    // completely intact under Classic; the device pages are exactly the same.
    const QSize preferred(theme::experimentalEnabled() ? 1480 : 1080, theme::experimentalEnabled() ? 720 : 700);
    const QScreen *screen = QApplication::primaryScreen();
    resize(screen ? preferred.boundedTo(screen->availableGeometry().size() - QSize(24, 48)) : preferred);
    // Below this the pages cannot show all of their controls. A window manager may still make it smaller.
    setMinimumSize(900, 600);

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
                                + QStringLiteral("\n") + (theme::experimentalEnabled() ? tr("Set or change the PIN: press and hold, or right-click.")
                                                                                       : tr("Set or change the PIN: the arrow next to this button.")));
        lockButton_->setAccessibleName(on ? tr("Unlocked") : tr("Locked"));
        if (lockButton_->property("unlocked").toBool() != on) {
            lockButton_->setProperty("unlocked", on);
            lockButton_->style()->unpolish(lockButton_);
            lockButton_->style()->polish(lockButton_);
        }
    };
    TrialBar::setKeepGate([](QWidget *bar, std::function<void()> keep) { unlock::Manager::instance().requestUnlockFor(bar, std::move(keep)); });
    theme::bindPresentation(lockButton_, [showLock] { showLock(unlock::Manager::instance().unlocked()); });
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, lockButton_, showLock);
    connect(lockButton_, &QToolButton::clicked, this, [this] {
        auto &m = unlock::Manager::instance();
        if (m.unlocked()) m.lock(false); else m.requestUnlock(this);
    });
    if (!theme::experimentalEnabled()) setCentralWidget(tabs_);
    if (!theme::experimentalEnabled()) {
        // On the middle line of the tabs: the corner is as high as their strip, the key is not.
        auto *corner = new QWidget;
        auto *line = new QHBoxLayout(corner);
        line->setContentsMargins(0, 0, theme::GAP_XS, 0);
        line->addWidget(lockButton_, 0, Qt::AlignVCenter);
        tabs_->setCornerWidget(corner, Qt::TopRightCorner);
        new ClassicStrip(tabs_, corner);
    }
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
        if (theme::experimentalEnabled()) lighting_->setAccess(lightingAccess_->controls(lighting_));
        else static_cast<QVBoxLayout *>(lighting_->layout())->insertWidget(0, lightingAccess_->controls(lighting_));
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
        auto *zone = zone4_ = new Zone4Tab(*lightingAccess_);
        if (reactiveLighting_) {
            // The zones, live effects and Resource Reactive as sections under the access bar.
            auto *page = new QWidget;
            auto *layout = new QVBoxLayout(page);
            auto *pages = new LightingPages(page);
            if (theme::experimentalEnabled()) pages->setWings(lightingAccess_->controls(page), nullptr);
            else layout->addWidget(lightingAccess_->controls(page));
            pages->addPage(zone, QStringLiteral("zones"), tr("Zones"), tr("Effect, brightness and four zone colours"));
            addReactivePages(pages);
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
        auto *pages = new LightingPages(page);
        if (theme::experimentalEnabled()) pages->setWings(lightingAccess_->controls(page), nullptr);
        else layout->addWidget(lightingAccess_->controls(page));
        addReactivePages(pages);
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
            [home] { return home->fanBusy() || home->fanRecoveryPending(); },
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
    connect(home_, &HomeTab::whatsNewRequested, this, [this] { showWhatsNew(false); });
    connect(optimize_, &OptimizeTab::presetApprovalCheckRequested, this, &MainWindow::checkPresetApprovals);
    connect(optimize_, &OptimizeTab::waitingApprovalsRequested, this, &MainWindow::showApprovalList);
    connect(optimize_, &OptimizeTab::approvalCountRequested, this, [this] { collectApprovals([](const presetapprovals::Report &) {}); });
    connect(optimize_, &OptimizeTab::settingRequested, this, &MainWindow::openSetting);
    connect(optimize_, &OptimizeTab::attentionRequested, this, [this] { showTab(QStringLiteral("Optimizations")); });
    connect(optimize_, &OptimizeTab::sceneRequested, this, [this](const QString &name) {
        showTab(QStringLiteral("Scenes"));
        auto *lazy = dynamic_cast<LazyWidget *>(tabs_->currentWidget());
        if (auto *page = lazy ? qobject_cast<ScenesTab *>(lazy->content()) : nullptr) page->openScene(name);
    });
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
        // The NVIDIA page would go on showing the values typed in before, and Apply would send them again.
        // "failed" too: the rollback may have ended at stock.
        if (nvidia_ && step == QLatin1String("GPU curve")
            && (state == QLatin1String("returned_ok") || state == QLatin1String("deferred_returned_unverified") || state.endsWith(QLatin1String("failed"))))
            QTimer::singleShot(0, nvidia_, &NvidiaTab::curveWrittenByScene);
    });
    // MangoHud overlay line: kept in a file the overlay's `exec=cat` reads (see mangohud.h).
    connect(scenes_, &SceneEngine::finished, this, &MainWindow::updateOverlay);
    // The same mode can have new firmware/PBO values after scene application.
    if (ryzen_) connect(scenes_, &SceneEngine::finished, ryzen_, &RyzenTab::refreshAdvanced, Qt::QueuedConnection);
    if (ryzen_) connect(scenes_, &SceneEngine::activeSceneChanged, ryzen_, &RyzenTab::refreshAdvanced, Qt::QueuedConnection);
    // So can the firmware limits, with the Firmware page open. A mode change is given the time the firmware takes to load
    // its limits; during a scene the scene's own end reads them.
    if (fwattr_) {
        connect(scenes_, &SceneEngine::finished, fwattr_, &FwattrTab::refreshOnEntry, Qt::QueuedConnection);
        connect(scenes_, &SceneEngine::activeSceneChanged, fwattr_, &FwattrTab::refreshOnEntry, Qt::QueuedConnection);
        connect(&pp::Watcher::instance(), &pp::Watcher::changed, fwattr_, [this] {
            QTimer::singleShot(500, fwattr_, [this] { if (!scenes_->operationActive()) fwattr_->refreshOnEntry(); });
        });
    }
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
    QSettings startupSettings = guisettings::open();
    const QString defaultMode = theme::experimentalEnabled() && startupSettings.value(QStringLiteral("ui/restore_last_page"), true).toBool()
        ? QStringLiteral("last") : QStringLiteral("Home");
    const QString mode = startupSettings.value(workspace + QStringLiteral("startup"), defaultMode).toString();
    const QString last = mode == QLatin1String("last")
        ? startupSettings.value(workspace + QStringLiteral("last_page"), theme::experimentalEnabled() ? startupSettings.value(QStringLiteral("ui/last_page"), QStringLiteral("Home")) : QVariant(QStringLiteral("Home"))).toString() : mode;
    tabs_->setCurrentIndex(0);
    if (const int i = pageIndex(last); tabs_->isTabEnabled(i)) tabs_->setCurrentIndex(i);
    syncExperimentalNavigation();
    crashlog::setPage(tabs_->tabBar()->tabData(tabs_->currentIndex()).toString());
    connect(tabs_, &QTabWidget::currentChanged, this, [this, workspace](int i) {
        if (i < 0 || i >= tabs_->count()) return;
        crashlog::setPage(tabs_->tabBar()->tabData(i).toString());
        syncExperimentalNavigation();
        QSettings settings = guisettings::open();
        settings.setValue(workspace + QStringLiteral("last_page"), tabs_->tabBar()->tabData(i).toString());
    });
    auto *navigationPreferences = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F")), this);
    navigationPreferences->setContext(Qt::WidgetWithChildrenShortcut);
    connect(navigationPreferences, &QShortcut::activated, this, &MainWindow::showNavigationPreferences);
    tabs_->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tabs_->tabBar(), &QWidget::customContextMenuRequested, this, [this] { showNavigationPreferences(); });
    QSettings windowSettings = guisettings::open();
    restoreGeometry(windowSettings.value(QStringLiteral("ui/window_geometry")).toByteArray());
    connect(&operations::events(), &operations::Events::changed, this, &MainWindow::sampleOperations);
    connect(qApp, &QGuiApplication::commitDataRequest, this, &MainWindow::returnFansAtSessionEnd);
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
    // One jump can change the page and then what is open on it: only where it ends is a step of the history.
    historyTimer_ = new QTimer(this);
    historyTimer_->setSingleShot(true);
    connect(historyTimer_, &QTimer::timeout, this, &MainWindow::recordVisit);
    const auto moved = [this] { if (!replayingPageHistory_) historyTimer_->start(0); };
    connect(tabs_, &QTabWidget::currentChanged, this, moved);
    connect(optimize_, &OptimizeTab::moved, this, moved);
    connect(optimize_, &OptimizeTab::stepRequested, this, &MainWindow::stepPageHistory);
    moved();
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
            guisettings::open().setValue(QStringLiteral("ui/window_geometry"), saveGeometry());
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

int MainWindow::pageIndex(const QString &id) const {
    for (int i = 0; i < tabs_->count(); ++i)
        if (tabs_->tabBar()->tabData(i).toString() == id) return i;
    return -1;
}

void MainWindow::addReactivePages(LightingPages *pages) {
    pages->addPage(reactiveLighting_->liveEffectsPage(pages), QStringLiteral("live"), tr("Live effects"),
                   tr("Sound and screen effects"));
    pages->addPage(reactiveLighting_->resourcePage(pages), QStringLiteral("resource"), tr("Resource Reactive"),
                   tr("System load and sensors as key gauges"));
}

void MainWindow::arrangeTabs() {
    assignPageIds();
    const auto &originalNames = navigationPageIds();
    int target = 0;
    for (const QString &id : originalNames) {
        const int from = pageIndex(id);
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
// and the top bar only selects pages that were actually created by hardware gates.
void MainWindow::installExperimentalShell() {
    expShell_ = new shell::Backdrop(this);
    expShell_->setObjectName(QStringLiteral("expShell"));
    auto *column = new QVBoxLayout(expShell_);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    expBar_ = new shell::TopBar;
    expBar_->setModel(sysinfo::dmiClean(QStringLiteral("product_version")).value_or(QStringLiteral("v" CENTURION_VERSION)));
    column->addWidget(expBar_);

    // What the machine is doing right now, on every page: its health, the power profile and the
    // active scene. Read-only (same sources as the MangoHud line); a click opens the page.
    connect(expBar_->healthChip(), &QPushButton::clicked, this, [this] { showTab(QStringLiteral("Health")); });
    connect(health_, &HealthTab::levelChanged, this, &MainWindow::syncHealthChip);
    theme::bindPresentation(expBar_, [this] { syncHealthChip(expBar_->healthChip()->property("healthLevel").isValid()
        ? expBar_->healthChip()->property("healthLevel").toInt() : -1); });
    const auto chip = [this](const char *page) {
        auto *c = new QPushButton;
        c->setObjectName(QStringLiteral("expChip"));
        c->setCursor(Qt::PointingHandCursor);
        c->hide();
        const QString id = QString::fromLatin1(page);
        connect(c, &QPushButton::clicked, this, [this, id] { showTab(id); });
        expBar_->addState(c);
        return c;
    };
    expProfileChip_ = chip("Home");
    expProfileChip_->setIconSize(QSize(10, 10));
    expSceneChip_ = chip("Scenes");
    expSceneChip_->setIconSize(QSize(16, 16));
    theme::bindPresentation(expSceneChip_, [chip=expSceneChip_] { chip->setIcon(experimentalui::navigationIcon(QStringLiteral("Scenes"))); });
    connect(&theme::events(), &theme::ThemeEvents::themeChanged, this, [this](quint64) { refreshStatusChipTheme(); });
    connect(scenes_, &SceneEngine::finished, this, &MainWindow::syncStatusChips);
    connect(scenes_, &SceneEngine::activeSceneChanged, this, &MainWindow::syncStatusChips);
    connect(&pp::Watcher::instance(), &pp::Watcher::changed, this, &MainWindow::syncStatusChips);

    // Four round keys of one size: find, lock, operations, favourites.
    const auto tool = [](const QString &name, const QString &keys) {
        auto *b = new QPushButton;
        b->setObjectName(QStringLiteral("expRound"));
        b->setCursor(Qt::PointingHandCursor);
        b->setIconSize(QSize(18, 18));
        b->setAccessibleName(name);
        b->setToolTip(name + QStringLiteral("  ·  ") + keys);
        return b;
    };
    auto *find = tool(tr("Jump to a page or a control"), QStringLiteral("Ctrl+K"));
    theme::bindPresentation(find, [find] { find->setIcon(experimentalui::searchIcon(theme::FG_DIM)); });
    connect(find, &QPushButton::clicked, this, &MainWindow::showQuickNavigator);
    expOperations_ = tool(tr("Active operations"), QStringLiteral("Ctrl+Shift+O"));
    connect(expOperations_, &QPushButton::clicked, this, &MainWindow::showOperations);
    expFavorites_ = tool(tr("Navigation favorites and startup page"), QStringLiteral("Ctrl+Shift+F"));
    connect(expFavorites_, &QPushButton::clicked, this, &MainWindow::showNavigationPreferences);
    theme::bindPresentation(expOperations_, [this] {
        expOperations_->setIcon(experimentalui::navigationIcon(QStringLiteral("Operations")));
        expFavorites_->setIcon(experimentalui::navigationIcon(QStringLiteral("Favorites")));
    });
    lockButton_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    lockButton_->setPopupMode(QToolButton::DelayedPopup);
    lockButton_->setIconSize(QSize(20, 20));
    lockButton_->setMinimumHeight(0);
    lockButton_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(lockButton_, &QWidget::customContextMenuRequested, this, [this](const QPoint &at) { lockButton_->menu()->popup(lockButton_->mapToGlobal(at)); });
    for (QWidget *key : std::initializer_list<QWidget *>{find, lockButton_, expOperations_, expFavorites_}) expBar_->addTool(key);

    tabs_->tabBar()->hide();
    tabs_->setObjectName(QStringLiteral("expPageStack"));
    tabs_->setAttribute(Qt::WA_StyledBackground, false);
    // A gutter around every page, so content never touches the window edge.
    auto *pageHost = new QWidget;
    auto *pageLayout = new QVBoxLayout(pageHost);
    pageLayout->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);  // pages add their own 8 px
    pageLayout->addWidget(tabs_);
    column->addWidget(pageHost, 1);
    setCentralWidget(expShell_);

    auto *quick = new QShortcut(QKeySequence(QStringLiteral("Ctrl+K")), this);
    quick->setContext(Qt::ApplicationShortcut);
    connect(quick, &QShortcut::activated, this, &MainWindow::showQuickNavigator);
    auto *names = new QShortcut(QKeySequence(QStringLiteral("Ctrl+B")), this);
    names->setContext(Qt::ApplicationShortcut);
    connect(names, &QShortcut::activated, this, [this] { setNavigationNamesHidden(!expNamesHidden_); });
    // Ctrl+1…9: the Nth page in the top bar (it lists only the pages this machine has).
    for (int n = 1; n <= 9; ++n) {
        auto *page = new QShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(n)), this);
        connect(page, &QShortcut::activated, this, [this, n] {
            if (n > expNavButtons_.size()) return;
            auto *button = expNavButtons_[n - 1];
            if (button->isEnabled()) button->click();
            else if (coSearchNavigationLocked_) statusBar()->showMessage(privileged::coSearchUnavailable(), 5000);
        });
    }
    // A narrow window drops the names by itself; this is the user's own choice.
    expNamesHidden_ = guisettings::open().value(QStringLiteral("ui/rail_collapsed"), false).toBool();
    expBar_->setNamesWanted(!expNamesHidden_);
    rebuildExperimentalNavigation();
    syncStatusChips();
}

void MainWindow::rebuildExperimentalNavigation() {
    if (!expBar_) return;
    for (QPushButton *old : std::as_const(expNavButtons_)) {
        // A deferred old auto-exclusive button must not compete with the new keys.
        old->setAutoExclusive(false);
        old->hide();
        old->setParent(nullptr);
        old->deleteLater();
    }
    expNavButtons_.clear();
    for (int i = 0; i < tabs_->count(); ++i) {
        const QString id = tabs_->tabBar()->tabData(i).toString();
        const QString label = id == QLatin1String("Home") ? tr("Overview") : id == QLatin1String("Health") ? tr("Health")
            : id == QLatin1String("Optimizations") ? tr("Optimize")
            : id == QLatin1String("Ryzen Curve") || id == QLatin1String("Intel Undervolt") ? QStringLiteral("CPU")
            : id == QLatin1String("NVIDIA Curve") ? QStringLiteral("GPU") : tabs_->tabText(i);
        auto *button = new shell::NavigationButton;
        button->setObjectName(QStringLiteral("expNavButton"));
        button->setCheckable(true);
        button->setAutoExclusive(true);
        button->setFocusPolicy(Qt::TabFocus);  // a click has the pill; the focus frame is for the keyboard
        button->setProperty("navLabel", label);
        button->setProperty("pageId", id);
        button->setIconSize(QSize(20, 20));
        theme::bindPresentation(button, [button,id] { button->setIcon(experimentalui::navigationIcon(id)); });
        button->setText(label);
        button->setToolTip(navigationToolTip(id, tabs_->tabText(i), int(expNavButtons_.size()) + 1));
        button->setEnabled(tabs_->isTabEnabled(i));
        button->setCursor(Qt::PointingHandCursor);
        button->setAccessibleName(tabs_->tabText(i));
        QWidget *page = tabs_->widget(i);
        connect(button, &QPushButton::clicked, this, [this, page] {
            const int index = tabs_->indexOf(page);
            if (index >= 0 && tabs_->isTabEnabled(index)) tabs_->setCurrentIndex(index);
        });
        expNavButtons_.append(button);
    }
    expBar_->setNavigation(expNavButtons_);
    syncExperimentalNavigation();
}

/// The full name, what the page is for and its shortcut.
QString MainWindow::navigationToolTip(const QString &id, const QString &name, int position) const {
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
    QString text = id == QLatin1String("Home") ? tr("Overview") : name;
    if (position <= 9) text += QStringLiteral("  ·  Ctrl+%1").arg(position);
    if (const char *hint = hints.value(id)) text += QLatin1Char('\n') + tr(hint);
    return text;
}

void MainWindow::setNavigationNamesHidden(bool hidden) {
    if (!expBar_ || hidden == expNamesHidden_) return;
    expNamesHidden_ = hidden;
    expBar_->setNamesWanted(!hidden);
    guisettings::open().setValue(QStringLiteral("ui/rail_collapsed"), hidden);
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
    QSettings st = guisettings::open();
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
            if (const int i = pageIndex(pageId); tabs_->isTabEnabled(i)) {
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
                if (const int i = pageIndex(target.pageId); tabs_->isTabEnabled(i)) {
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
                if (const int i = pageIndex(target.id.mid(5)); tabs_->isTabEnabled(i)) { tabs_->setCurrentIndex(i); return; }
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
    if (expBar_) {
        menu.addSeparator();
        auto *names = menu.addAction(tr("Show page names"));
        names->setCheckable(true);
        names->setChecked(!expNamesHidden_);
        names->setShortcut(QKeySequence(QStringLiteral("Ctrl+B")));
        connect(names, &QAction::triggered, this, [this](bool on) { setNavigationNamesHidden(!on); });
    }
    menu.exec(QCursor::pos());
}

void MainWindow::syncExperimentalNavigation() {
    if (!expBar_) return;
    const int i = tabs_->currentIndex();
    if (i < 0 || i >= tabs_->count()) return;
    const QString id = tabs_->tabBar()->tabData(i).toString();
    for (auto *button : std::as_const(expNavButtons_))
        button->setChecked(button->property("pageId").toString() == id);
    expBar_->refit();  // a narrow bar names the current page only
}

void MainWindow::syncHealthChip(int level) {
    if (!expBar_) return;
    QPushButton *chip = expBar_->healthChip();
    chip->setProperty("healthLevel", level);
    chip->setVisible(level >= 0);
    if (level < 0) { expBar_->refit(); return; }
    const QString text = level >= 2 ? tr("Problem found") : level == 1 ? tr("Needs a look") : tr("All clear");
    chip->setProperty("fullText", text);
    chip->setAccessibleName(tr("Health") + QStringLiteral(": ") + text);
    chip->setToolTip(chip->accessibleName());
    chip->setIcon(glyphs::icon(level >= 2 ? QStringLiteral("missing") : level == 1 ? QStringLiteral("notice") : QStringLiteral("ok")));
    expBar_->refit();
}

void MainWindow::syncStatusChips() {
    if (!expProfileChip_) return;
    const QString profile = pp::Watcher::instance().current().value_or(QString());
    expProfileChip_->setVisible(!profile.isEmpty());
    if (!profile.isEmpty()) {
        const QString name = HomeTab::profileLabel(profile);
        expProfileChip_->setProperty("fullText", name);
        expProfileChip_->setToolTip(tr("Power profile") + QStringLiteral(": ") + name);
        expProfileChip_->setAccessibleName(expProfileChip_->toolTip());
    }
    expProfileChip_->setProperty("profileId", profile);
    refreshStatusChipTheme();
    const QString scene = scenes::activeScene();
    expSceneChip_->setVisible(!scene.isEmpty());
    expSceneChip_->setProperty("fullText", QString(scene).replace(QLatin1Char('&'), QLatin1String("&&")));  // no mnemonic
    expSceneChip_->setToolTip(tr("Active scene") + QStringLiteral(": ") + scene);
    expSceneChip_->setAccessibleName(expSceneChip_->toolTip());
    expBar_->refit();
}

void MainWindow::refreshStatusChipTheme() {
    if (!expProfileChip_) return;
    const QString profile = expProfileChip_->property("profileId").toString();
    if (!profile.isEmpty()) expProfileChip_->setIcon(experimentalui::dotIcon(QColor(theme::profileAccent(pp::meaning(profile)))));
}

QStringList MainWindow::activeOperations() const {
    return privileged::activeOperations() + activeGuiOperations();
}

static bool firmwareUpdateRunning(const QObject *window) {
    for (auto *process : window->findChildren<QProcess *>(QStringLiteral("firmwareUpdateProcess")))
        if (process->state() != QProcess::NotRunning) return true;
    return false;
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
    if ((lighting_ && lighting_->operationActive()) || (zone4_ && zone4_->operationActive())) out << tr("Lighting");
    if (health_->backup() && health_->backup()->operationActive()) out << tr("Backup / restore");
    if (health_->cooling() && health_->cooling()->operationActive()) out << tr("Cooling test");
    for (auto *trial : findChildren<TrialBar *>()) if (trial->running()) out << tr("Curve trial");
    for (auto *box : findChildren<CpuStressBox *>()) if (box->operationActive()) out << tr("CPU stress test");
    for (auto *box : findChildren<GpuStressBox *>()) if (box->operationActive()) out << tr("GPU stress test");
    for (auto *box : findChildren<MemTestBox *>()) if (box->operationActive()) out << tr("Memory test");
    for (auto *box : findChildren<CoSearchDialog *>()) if (box->operationActive()) out << tr("CO Search");
    if (firmwareUpdateRunning(this)) out << tr("Firmware update");
    out.removeDuplicates();
    return out;
}

bool MainWindow::prepareForSignalExit() {
    bool ready = true;
    for (auto *intel : findChildren<IntelTab *>()) {
        if (intel->trialActive() && !intel->prepareForShutdown()) ready = false;
    }
    for (auto *dialog : findChildren<CoSearchDialog *>()) {
        if (!dialog->prepareForShutdown()) ready = false;
    }
    if (firmwareUpdateRunning(this)) ready = false;  // the exit is asked again when it ends
    // Nobody can answer the question of canQuit() here, and the fan guard ends with this process.
    if (home_->hasGuardedFans() && !exitFansAsked_) {
        exitFansAsked_ = true;
        home_->setAllFansAuto();
        QTimer::singleShot(EXIT_FANS_MS, this, [this] { exitFansLate_ = true; operations::notifyChanged(); });
    }
    if (exitFansAsked_ && !exitFansLate_ && home_->fanBusy()) ready = false;
    return ready;
}

void MainWindow::returnFansAtSessionEnd() {
    if (!home_->hasGuardedFans()) return;
    // The session waits for this handler, not for the process: the fan writes have to end in here.
    QEventLoop loop;
    connect(&operations::events(), &operations::Events::changed, &loop, [this, &loop] { if (!home_->fanBusy()) loop.quit(); }, Qt::QueuedConnection);
    QTimer::singleShot(EXIT_FANS_MS, &loop, &QEventLoop::quit);
    home_->setAllFansAuto();
    if (home_->fanBusy()) loop.exec(QEventLoop::ExcludeUserInputEvents);
}

bool MainWindow::canQuit() {
    if (exitFansLate_ && !firmwareUpdateRunning(this)) return true;  // a quit signal has waited long enough for the fans
    const auto active = activeOperations();
    if (!active.isEmpty()) {
        QMessageBox::information(this, tr("Exit deferred"), tr("Finish the active operations before exiting Centurion.") + QStringLiteral("\n\n") + active.join(QLatin1Char('\n')));
        return false;
    }
    // At the end of the session nobody is there to answer, and refusing would cancel the logout.
    if (home_->hasGuardedFans() && !qApp->isSavingSession() && !exitFansAsked_) {
        QMessageBox box(QMessageBox::Question, tr("Fan recovery before exiting"),
            tr("A guarded fixed fan target or unverified Auto recovery remains. Return the fans to Auto before exiting?"),
            QMessageBox::Yes | QMessageBox::Cancel, this);
        box.setObjectName(QStringLiteral("guardedFans"));
        box.setDefaultButton(QMessageBox::Cancel);
        // Firmware that never confirms Auto must not keep Centurion open for good.
        QPushButton *leave = nullptr;
        if (home_->fanRecoveryFailed()) leave = box.addButton(tr("Exit anyway"), QMessageBox::DestructiveRole);
        const int answer = box.exec();
        if (!leave || box.clickedButton() != leave) {
            if (answer == QMessageBox::Yes) home_->setAllFansAuto();
            return false;  // a later exit is possible after verified recovery
        }
    }
    QStringList unsaved;
    for (const auto *page : findChildren<ScenesTab *>()) if (page->hasUnappliedChanges()) unsaved << tr("Scenes");
    if ((lighting_ && lighting_->hasUnappliedChanges()) || (zone4_ && zone4_->hasUnappliedChanges())) unsaved << tr("Lighting");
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

MainWindow::Visit MainWindow::currentVisit() const {
    QWidget *page = tabs_->currentWidget();
    return {page, page == optimize_ ? optimize_->place() : QJsonObject()};
}

void MainWindow::recordVisit() {
    historyTimer_->stop();
    const Visit now = currentVisit();
    if (!now.page) return;
    const Visit last = pageHistory_.value(pageHistoryPos_);
    if (now == last) return;
    if (now.page == last.page && last.place.isEmpty()) {
        pageHistory_[pageHistoryPos_] = now;  // Optimizations has its rows now
        return;
    }
    pageHistory_ = pageHistory_.mid(0, pageHistoryPos_ + 1);
    pageHistory_.append(now);
    if (pageHistory_.size() > 50) pageHistory_.removeFirst();
    pageHistoryPos_ = int(pageHistory_.size()) - 1;
    syncHistoryKeys();
}

void MainWindow::syncHistoryKeys() { optimize_->setSteps(pageHistoryPos_ > 0, pageHistoryPos_ + 1 < pageHistory_.size()); }

void MainWindow::stepPageHistory(int delta) {
    if (historyTimer_->isActive()) recordVisit();
    const int next = pageHistoryPos_ + delta;
    if (next < 0 || next >= pageHistory_.size()) return;
    const Visit to = pageHistory_.at(next);
    const int index = tabs_->indexOf(to.page);
    if (index < 0) return;
    if (!tabs_->isTabEnabled(index)) {
        if (coSearchNavigationLocked_) statusBar()->showMessage(privileged::coSearchUnavailable(), 5000);
        return;
    }
    replayingPageHistory_ = true;
    pageHistoryPos_ = next;
    tabs_->setCurrentIndex(index);
    if (to.page == optimize_) optimize_->openPlace(to.place);
    pageHistory_[next] = currentVisit();  // a preset may be gone by now: what is shown instead is no new step
    replayingPageHistory_ = false;
    syncHistoryKeys();
}

void MainWindow::showQuickNavigator() { uinavigator::open(tabs_, this); }

// The selector rail hugs its keys: document mode would stretch the tab bar (and
// so the rail painted behind it) across the whole window. Text tabs size
// themselves. The style sheet shifts the bar right by the brand inset without
// shortening it, so a narrow window is capped here too: the bar then ends at
// the window edge and shows its scroll buttons instead of running off-screen.
void MainWindow::fitTabs() {
    if (!tabs_ || theme::experimentalEnabled()) return;
    QTabBar *bar = tabs_->tabBar();
    const int room = tabs_->width() - theme::brandInset() - 8;
    const int w = std::max(120, std::min(bar->sizeHint().width(), room));
    if (w != tabW_) { tabW_ = w; bar->setMaximumWidth(w); }
}

void MainWindow::resizeEvent(QResizeEvent *e) {
    QMainWindow::resizeEvent(e);
    crashlog::setWindow(size());
    fitTabs();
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
    // First time the window opens (not the tray-only start): the setup wizard, once per user.
    if (!wizardChecked_) {
        wizardChecked_ = true;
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
    optimize_->setPresetApprovalCheck(true, false);
    presetapprovals::check(this, [this](presetapprovals::CheckResult result) {
        approvalsChecking_ = false;
        if (approvalRecheckQueued_) {
            approvalRecheckQueued_ = false;
            checkPresetApprovals();
            return;
        }
        optimize_->setPresetApprovalCheck(false, result == presetapprovals::CheckResult::Complete);
    });
}

void MainWindow::showUpdateNotes() {
    if (!isVisible() || !updateNotesPending_) return;
    updateNotesPending_ = false;
    showWhatsNew(true);
}

void MainWindow::showWhatsNew(bool atStart) {
    whatsnew::Actions actions;
    actions.openApprovals = [this] { showApprovalList(); };
    actions.changePin = [this] { unlock::Manager::instance().changePin(this); };
    actions.openPage = [this](const QString &page) { showTab(page); };
    whatsnew::show(this, actions, atStart);
    collectApprovals([this](const presetapprovals::Report &report) { whatsnew::setApprovals(this, report); });
}

void MainWindow::showApprovalList() {
    presetapprovals::Actions actions;
    actions.collect = [this](auto done) {
        collectApprovals([this, done](const presetapprovals::Report &report) {
            whatsnew::setApprovals(this, report);
            done(report);
        });
    };
    actions.openPage = [this](const QString &page) { showTab(page); };
    actions.reviewPreset = [this](const QString &name) { optimize_->reviewPreset(name); };
    actions.approve = [this](QWidget *window, const QStringList &names, auto done) { optimize_->approveWaiting(window, names, std::move(done)); };
    presetapprovals::showList(this, actions);
}

void MainWindow::collectApprovals(std::function<void(const presetapprovals::Report &)> done) {
    presetapprovals::check(this, [this, done = std::move(done)](presetapprovals::CheckResult result) {
        using presetapprovals::Waiting;
        presetapprovals::Report report;
        if (!approvalsChecking_) optimize_->setPresetApprovalCheck(false, result == presetapprovals::CheckResult::Complete);
        if (result == presetapprovals::CheckResult::Failed)
            report.notes << tr("The approved copies of the presets could not be checked.");
        struct Asked { QString scene; scenes::ApprovalRequest request; bool game = false; };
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
        if (const auto name = OptimizeTab::gameGpuProfile(); !name.isEmpty()) {
            asked.append({name, {QStringLiteral("GPU curve"), scenes::gpuCurveRequest(name)}, true});
            payloads.append(asked.last().request.payload);
        }
        report.waiting = optimize_->waitingApprovals(sceneUse);
        const auto presets = report.waiting.size();
        if (asked.isEmpty()) { optimize_->setOtherApprovals(0); done(report); return; }
        // Root keeps these approvals as digests only it can read: it answers yes or no for each exact request.
        privileged::run(privileged::helperPath(QStringLiteral("tune-profile-helper")),
                        QJsonObject{{"op", "scene_approvals"}, {"payloads", payloads}}, this,
                        [this, report, asked, presets, done](const privileged::Result &r) mutable {
            const auto approved = r.json.value("approved").toArray();
            if (!r.ok() || approved.size() != asked.size()) {
                report.notes << tr("The approvals of the scenes could not be checked: %1").arg(r.message());
                done(report);
                return;
            }
            if (!r.json.value("pin_set").toBool()) report.notes << tr("No unlock PIN is set yet. Set one with the lock button at the top first.");
            // One row per scene, and one for each trial and the games' GPU profile, which are approved elsewhere.
            QStringList order;
            QMap<QString, QStringList> steps;
            QList<Waiting> trials;
            for (qsizetype i = 0; i < asked.size(); ++i) {
                if (approved.at(i).toBool()) continue;
                const auto &[scene, request, game] = asked.at(i);
                if (game) {
                    trials.append({Waiting::GameGpu, scene, tr("Not applied with these values from the unlocked window"), tr("Game launches")});
                    continue;
                }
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
            optimize_->setOtherApprovals(int(report.waiting.size() - presets));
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
    if (safeModeRunning_ || safeModePending_ || home_->muxOperationActive() || scenes_->operationActive() || optimize_->busy()
        || health_->backup()->operationActive() || health_->cooling()->operationActive()
        || (ryzen_ && (ryzen_->operationActive() || ryzen_->trialActive())))
        return true;
    for (auto *box : findChildren<CpuStressBox *>())
        if (box->operationActive()) return true;
    for (auto *page : findChildren<TestingPage *>())
        if (page->operationActive()) return true;
    return firmwareUpdateRunning(this);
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
                : navigationToolTip(id, button->accessibleName(), i + 1));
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

void MainWindow::openSetting(const QString &key) {
    const QString home = OptimizeTab::homeOf(key);
    showTab(home.isEmpty() ? QStringLiteral("Optimizations") : QStringLiteral("Health"));
    if (home.isEmpty() ? tabs_->currentWidget() != optimize_
                       : tabs_->currentWidget() != health_ || !health_->openNavigationTarget(QStringLiteral("tool:") + home.left(1).toUpper() + home.mid(1) + QStringLiteral(" tuning"))) return;
    if (!key.isEmpty()) optimize_->navigateSetting(key);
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
    if (!isMinimized()) guisettings::open().setValue(QStringLiteral("ui/window_geometry"), saveGeometry());
    if (!isMinimized()) {
        unlock::Manager::instance().lock(true);
        if (lightingAccess_) lightingAccess_->release();
    }
    QMainWindow::hideEvent(e);
    QTimer::singleShot(2000, this, [this] { if (!isVisible()) trimHeap(); });
}

void MainWindow::closeEvent(QCloseEvent *e) {
    if (!isMinimized()) guisettings::open().setValue(QStringLiteral("ui/window_geometry"), saveGeometry());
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
