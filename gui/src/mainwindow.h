#pragma once
#include <QDeadlineTimer>
#include <QMainWindow>
#include <QJsonObject>
#include <QList>
#include <QStringList>
#include <functional>
#include <optional>

class AmdGpuTab;
class FwattrTab;
class HealthTab;
class HomeTab;
class LauncherWatch;
class DriftWatch;
class LidWatch;
class SmartWatch;
class SceneEngine;
class GlobalShortcuts;
class IntelTab;
class LightingTab;
class Zone4Tab;
class ReactiveLighting;
class LightingAccess;
class LightingPages;
class NvidiaTab;
class OptimizeTab;
class RyzenTab;
class QTabWidget;

class QToolButton;
class QFrame;

class QLabel;
class QPushButton;
namespace shell { class Backdrop; class TopBar; }
namespace presetapprovals { struct Report; }

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    /// Everything that waits for the user's approval, asked read-only.
    void collectApprovals(std::function<void(const presetapprovals::Report &)> done);
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    HomeTab *home() const { return home_; }
    RyzenTab *ryzen() const { return ryzen_; }  // nullptr on non-AMD CPUs
    IntelTab *intel() const { return intel_; }  // nullptr on non-Intel CPUs
    NvidiaTab *nvidia() const { return nvidia_; }
    AmdGpuTab *amdgpu() const { return amdgpu_; }  // nullptr without an amdgpu card
    OptimizeTab *optimize() const { return optimize_; }
    FwattrTab *fwattr() const { return fwattr_; }
    LightingTab *lighting() const { return lighting_; }  // nullptr without a Spectrum keyboard
    ReactiveLighting *reactiveLighting() const { return reactiveLighting_; }
    LightingAccess *lightingAccess() const { return lightingAccess_; }
    SceneEngine *scenes() const { return scenes_; }
    GlobalShortcuts *shortcuts() const { return shortcuts_; }
    HealthTab *health() const { return health_; }
    LauncherWatch *launchers() const { return launchers_; }
    DriftWatch *drift() const { return drift_; }
    SmartWatch *smart() const { return smart_; }
    LidWatch *lid() const { return lid_; }
    /// Creates the NVIDIA tab if the dGPU has appeared since start-up (after
    /// "Bring NVIDIA back" / leaving iGPU-only). Returns the tab, or nullptr.
    NvidiaTab *ensureNvidiaTab();
    NvidiaTab *newNvidiaTab();
    /// Set by the tray's Quit: closeEvent then really closes instead of hiding.
    bool canQuit();
    /// Closing the window stops the live measurements: asks first and names them. False: keep the window open.
    bool confirmStopMeasurements();
    /// False: something still has to end. Asked again whenever an operation changes, and by itself when the fans took too long.
    bool prepareForSignalExit();
    /// The session manager announces the end: fixed fan speeds go back to Auto, and the exit waits for them.
    void prepareForSessionEnd();
    void setForceQuit(bool v) { forceQuit_ = v; }
    void setHideOnClose(bool v) { hideOnClose_ = v; }
    /// Shows (and raises) the window on the tab with this label.
    void showTab(const QString &label);
    /// Shows one setting of Optimize, on its page or in the tool of System tools that has it.
    void openSetting(const QString &key);
    /// Brings the window to the front. A maximized one stays maximized.
    void reveal();
    bool viewingScenes() const;
    /// Rewrites the MangoHud overlay file (active scene · power profile), or removes it when the overlay is off.
    void updateOverlay();
    /// Emergency safe mode: runs centurion-safe-mode (CPU/GPU curves, optimizations, fan boost, profile → safe
    /// defaults) and sets every fan back to Auto. Result in safeModeFinished; a second call while running is ignored.
    void runSafeMode();
    bool coSearchConflictingOperation() const;

Q_SIGNALS:
    void operationHistoryChanged();
    void nvidiaTabAdded();
    void safeModeFinished(bool ok, const QString &log);

protected:
    void closeEvent(QCloseEvent *e) override;
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;

private:
    void fitTabs();
    void assignPageIds();
    /// The tab with this canonical page id, or -1.
    int pageIndex(const QString &id) const;
    void addReactivePages(LightingPages *pages);
    void arrangeTabs();
    void showNavigationPreferences();
    void installExperimentalShell();
    void rebuildExperimentalNavigation();
    void setNavigationNamesHidden(bool hidden);
    void syncHealthChip(int level);
    QString navigationToolTip(const QString &id, const QString &name, int position) const;
    void syncExperimentalNavigation();
    void showQuickNavigator();
    void syncStatusChips();
    void refreshStatusChipTheme();
    /// A page, and what was open on it (Optimizations only).
    struct Visit { QWidget *page = nullptr; QJsonObject place; bool operator==(const Visit &) const = default; };
    Visit currentVisit() const;
    void recordVisit();
    void syncHistoryKeys();              ///< the back and forward keys of Optimizations
    void stepPageHistory(int delta);
    void refreshCoSearchLock();
    QStringList activeOperations() const;
    void showOperations();
    QStringList activeGuiOperations() const;
    void sampleOperations();
    QStringList observedOperations_, operationHistory_;
    bool safeModeRunning_ = false;
    bool safeModePending_ = false;
    bool coSearchNavigationLocked_ = false;
    QList<Visit> pageHistory_;
    QTimer *historyTimer_ = nullptr;
    int pageHistoryPos_ = -1;
    bool replayingPageHistory_ = false;
    QTabWidget *tabs_ = nullptr;
    int tabW_ = -1;
    shell::Backdrop *expShell_ = nullptr;    // Experimental: the window behind the pages
    shell::TopBar *expBar_ = nullptr;        // brand, page keys, state chips, tools
    QPushButton *expOperations_ = nullptr, *expFavorites_ = nullptr;
    QToolButton *lockButton_ = nullptr;  // unlock PIN (unlock.h): classic tab corner / experimental top bar
    QPushButton *expProfileChip_ = nullptr;  // top bar: current power profile
    QPushButton *expSceneChip_ = nullptr;    // top bar: active scene
    QList<QPushButton *> expNavButtons_;
    bool expNamesHidden_ = false;            // Ctrl+B: page keys without their names
    QWidget *mark_ = nullptr;  // brand: icon + wordmark, floated over the header bezel
    HomeTab *home_;
    RyzenTab *ryzen_ = nullptr;
    IntelTab *intel_ = nullptr;
    NvidiaTab *nvidia_ = nullptr;
    AmdGpuTab *amdgpu_ = nullptr;
    OptimizeTab *optimize_;
    FwattrTab *fwattr_ = nullptr;
    LightingTab *lighting_ = nullptr;
    Zone4Tab *zone4_ = nullptr;
    ReactiveLighting *reactiveLighting_ = nullptr;
    LightingAccess *lightingAccess_ = nullptr;
    SceneEngine *scenes_ = nullptr;
    GlobalShortcuts *shortcuts_;
    HealthTab *health_;
    LauncherWatch *launchers_ = nullptr;
    DriftWatch *drift_ = nullptr;
    SmartWatch *smart_ = nullptr;
    LidWatch *lid_ = nullptr;
    static constexpr int FAN_RETURN_MS = 5000;  // a logout does not wait longer for the firmware
    std::optional<QDeadlineTimer> fanReturn_;   // set once, when the session ends
    bool signalExit_ = false;                   // a quit signal came: nobody is there to answer about the fans
    void returnFansOnce();
    bool fansSettled() const;
    bool forceQuit_ = false, hideOnClose_ = false, wizardChecked_ = false;
    bool approvalsChecking_ = false, approvalRecheckQueued_ = false;
    bool updateNotesPending_ = false;
    void checkPresetApprovals();
    void showApprovalList();
    void showWhatsNew(bool atStart);
    void showUpdateNotes();
};
