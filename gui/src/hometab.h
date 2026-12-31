#pragma once
namespace onscreen { class PollPause; }
// Home tab: power-profile switcher + hardware inventory + live sensors.
// Port of home_tab.py.
#include "platformprofile.h"
#include "sysinfo.h"
#include <QHash>
#include <QSet>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

class HelperStream;
class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QGridLayout;
class QGroupBox;
class QFrame;
class QLabel;
class QProcess;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QTimer;

class SceneEngine;
namespace experimentalui { class TemperaturePlot; struct TemperatureLog; }
namespace livetiles { class Sparkline; class SensorCard; }

namespace dials { class Ring; class Rotor; }
namespace homeparts { class PowerMedal; }

class HomeTab : public QWidget {
    Q_OBJECT
public:
    explicit HomeTab(QWidget *parent = nullptr);
    ~HomeTab() override;
    void setSceneEngine(SceneEngine *eng);  // pause banner
    /// Health → Overview's worst level: a small badge in the header (hidden for -1 = no reading yet).
    void setHealthLevel(int level);

    /// `translated = false` gives the English name (the MangoHud overlay stays English).
    static QString profileLabel(const QString &profile, bool translated = true);
    static QString helperPath();
    /// Panel Over Drive support as the root helper last reported it (cached per user, so the Scenes tab
    /// can offer the row without a privileged call). nullopt = never probed yet.
    static std::optional<bool> panelOdSupported();
    static void notePanelOd(bool supported);
    /// White keyboard backlight (ideapad LED) on a keyboard without RGB: its maximum level, 0 = none.
    static int kbdBacklightMax();

    /// Also used by the tray menu.
    void applyProfile(const QString &profile);
    QStringList offeredProfiles() const { return pp::offeredProfiles(handler_); }
    std::optional<QString> currentProfile() const { return pp::currentProfile(handler_); }

    // Fan control for the tray menu (same sysfs writes / EC rules as the Home tab rows).
    struct FanInfo { QString key; QString name; int min; int max; int target; };  // target 0 = Auto, -1 = unknown; max 0 = unknown
    /// `cached`: what the page read in the last seconds, where it did; saves the blocking read while Home is open.
    QList<FanInfo> fanInfo(bool cached = false) const;
    bool fansMaxMode() const { return maxMode_; }
    bool fanBusy() const { return devicePending_ > 0; }
    bool fanRecoveryPending() const { return fanRecovery_; }
    /// Every attempt so far ended without a read-back of Auto, and nothing is on its way.
    bool fanRecoveryFailed() const { return fanRecovery_ && devicePending_ == 0; }
    bool hasGuardedFans() const { return fanRecovery_ || !lowManualFans_.isEmpty(); }
    bool operationActive() const { return applying_ || fanBusy() || muxWriting_; }
    bool muxOperationActive() const { return muxWriting_; }
    /// False when nothing was requested (locked controls or no fans).
    bool setAllFansMax();
    void setAllFansAuto() { exitMaxMode(); }
    /// The session ends and nobody watches the temperature any more: fixed speeds go back to Auto. False: nothing to
    /// return, or it would need a password that nobody is there to type.
    bool returnFixedFans();
    void setFanTarget(const QString &key, int rpm);  // rpm 0 = Auto (EC all-or-nothing rule applies)

    // Tray Quick Settings.
    /// Only forward a recent verdict from a visible Home session.
    QString limiterText() const;
    /// The EC's dGPU temperature while the GPU is awake and the sample is recent.
    std::optional<int> gpuTempC() const;
    /// The last temperature the Home chart kept and the highest of the last hour. Asks nothing of the hardware.
    struct RecentTemperature { std::optional<double> now, highest; };
    RecentTemperature recentTemperature(bool cpu) const;
    // Keeps the EC stream running for ~10 s while the tab is hidden (scene thermal policy, renewed each tick).
    void wantGpuTemp();
    /// charge_types choices and the selected one ("Long_Life"); empty without charge_types.
    QStringList chargeTypes() const;
    QString chargeType() const;
    void setChargeType(const QString &type) { setDevice(QStringLiteral("charge_type"), type); }

Q_SIGNALS:
    void navigationPreferencesRequested();
    /// Emitted after a successful switch (Firmware Attributes tab unlocks on "custom").
    void profileChanged(const QString &profile);
    /// The NVIDIA dGPU was rescanned and its driver loaded again.
    void dgpuRestored();
    /// *Setup wizard…* next to Device info.
    void setupWizardRequested();
    /// *What's new…* next to Setup wizard.
    void whatsNewRequested();
    /// Navigation request only; never applies tuning or changes device state.
    void openPageRequested(const QString &page);
    /// Something the user must hear about even with the window hidden (tray notification).
    void alert(const QString &title, const QString &message);

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;

private Q_SLOTS:
    void onCameraPrepareForSleep(bool sleeping);

private:
    onscreen::PollPause *pause_ = nullptr;
    /// A minimized window reads nothing; restored, it reads at once instead of at the next poll.
    void readWhenShown();
#ifdef CENTURION_HOME_TEST
    friend struct HomeTabTest;
    struct Isolated {};
    explicit HomeTab(Isolated) { readWhenShown(); }
#endif
    QVector<std::function<void()>> onFirstShow_;  // helper reads deferred until the tab is first shown
    QLabel *healthBadge_ = nullptr;
    experimentalui::TemperaturePlot *temperaturePlot_ = nullptr;
    std::shared_ptr<experimentalui::TemperatureLog> temperatureLog_;
    std::function<void()> temperatureSummary_;  ///< the numbers over the open chart
    class TemperatureMonitor *monitor_ = nullptr;
    void showMonitor();
    void rebuild();
    // GPU mode (MUX): read once on first show, switched through legion-gpu-helper.
    void readGpuMode();
    void setGpuMode(const QString &mode, bool force);
    QComboBox *gpuMode_ = nullptr;
    // iGPU mode, Panel Over Drive and "Bring NVIDIA back": all four exist or none.
    void readPanelExtras(bool first = false);
    void setIgpuMode(int index, bool force);
    void setPanelOd(bool on);
    void restoreDgpu(bool announce);
    void syncPanelLock();
    QLabel *igpuLabel_ = nullptr;
    QComboBox *igpuMode_ = nullptr;
    QCheckBox *panelOd_ = nullptr;
    std::optional<bool> panelOdOn_;  // as last read or written; unset = unknown
    QPushButton *dgpuBack_ = nullptr;
    bool panelReadPending_ = false;
    quint64 panelGen_ = 0;     // bumped by a write and a suspend: a read started before is old
    QTimer *live_ = nullptr;  // runs only while the tab is on screen
    bool gpuModeRead_ = false;
    quint64 gpuModeReadGen_ = 0;
    bool muxWriting_ = false;  // reserve through backup, firmware write and read-back
    // Banner when centurion-boot-guard / the login guard paused presets after a crash.
    void refreshGuard();
    QFrame *guardBanner_ = nullptr;
    QFrame *pauseBanner_ = nullptr;
    QPushButton *resumeScenes_ = nullptr;
    QLabel *guardText_ = nullptr;
    QPushButton *resumeBoot_ = nullptr, *resumeLogin_ = nullptr;
    void refreshSelection();
    void refreshLive();
    void showStatus(const QString &msg, int timeoutMs = 4000);
    void updateDescription(const std::optional<QString> &profile);
    QGroupBox *buildHardwareBox();
    QGroupBox *buildLiveBox();
    QGroupBox *buildDeviceBox();  // nullptr when the machine exposes none of it
    // The device rows' values come from EC-backed attributes (lenovo_wmi_other
    // fan*_input/fan*_target and ideapad toggles are ACPI/WMI method calls,
    // tens of ms each on a busy EC). They are read once per poll into a
    // snapshot — on the Live sweep's worker thread for the 2 s poll — and the
    // widgets are updated from it on the GUI thread.
    struct DeviceSnap {
        qint64 capturedAt = -1, suspendOffset = -1; // acquisition start, not delivery time
        QString charge;                       // raw charge_types line ("[Standard] Fast …")
        QList<QPair<QString, std::optional<bool>>> toggles;  // absent = unreadable
        QList<QPair<int, int>> fans;          // per fans_ row: (fanN_input, target); -1 = unreadable
        std::optional<QString> fullSpeedRaw;  // fullSpeedFile_ content (sysfs flag), unset when not read
        int kbdLevel = -1;                    // white keyboard backlight level, -1 = no LED / unreadable
        QString chargeLimit, chargeBehaviour; // charge_control_end_threshold / charge_behaviour, when offered
    };
    struct DevicePaths {
        QString chargeFile, ideapadDir, fanHwmon, fullSpeedFile;
        QStringList toggleKeys, fanKeys;
        QString kbdLed;
        QString chargeLimitFile, chargeBehaviourFile;
    };
    DevicePaths devicePaths() const;
    void addFirmwareLevels(const std::function<void(QWidget *, bool)> &place, const QJsonObject &levels);
    static DeviceSnap readDevice(const DevicePaths &p);
    bool hasDeviceRows() const { return charge_ || chargeLimit_ || chargeBehaviour_ || !toggles_.isEmpty() || !fans_.isEmpty() || fullSpeed_ || kbdBl_; }
    void refreshDevice(); // synchronous safety/transaction readback
    void refreshDeviceAsync(); // bounded single-flight presentation read
    void applyDevice(const DeviceSnap &snap);
    void setDevice(const QString &key, const QString &value);

    std::optional<pp::Handler> handler_;
    QHash<QString, QPushButton *> buttons_;
    QButtonGroup *group_ = nullptr;
    QGridLayout *grid_ = nullptr;
    bool profilesAcross_ = false;  // the profile card spans the page: its keys stand side by side
    QLabel *description_ = nullptr;
    QLabel *status_ = nullptr;
    QTimer *statusTimer_ = nullptr;
    bool applying_ = false;

    struct LiveRow { QLabel *key; QLabel *value; std::function<std::optional<QString>()> getter; std::optional<sysinfo::PresentationMetric> metric;
                    livetiles::Sparkline *spark; QString unit; bool largest;
                    QLabel *detail = nullptr;                      // big number in `value`, the rest here
                    std::function<void(const QString &)> show; };  // draws the reading itself (Experimental cards)
    QList<LiveRow> liveRows_;
    void showReading(const LiveRow &live, const QString &text);
    // Experimental: the two processors as cards with a crest dial, beside the power profiles.
    livetiles::SensorCard *cpuCard_ = nullptr, *gpuCard_ = nullptr;
    void buildProcessorCards();
    QLabel *gpuLiveDetail_ = nullptr, *sceneStatus_ = nullptr;
    homeparts::PowerMedal *medal_ = nullptr;
    QLabel *medalName_ = nullptr;
    dials::Ring *batteryRing_ = nullptr;
    struct CcdRow { QLabel *name, *temp, *detail; };
    QMap<QString, CcdRow> ccdRows_;                // "CCD0" → its row in the CPU card
    CcdRow &ccdRow(const QString &name);
    std::optional<sysinfo::PresentationReading> batteryDisplay_;
    QGroupBox *livePanel_ = nullptr;
    bool gpuRuntimeActive_ = false;
    QLabel *gpuLiveKey_ = nullptr, *gpuLiveValue_ = nullptr;
    livetiles::Sparkline *gpuSpark_ = nullptr;
    // "What limits the machine now": live temperatures and CPU power against the firmware targets.
    QLabel *limiter_ = nullptr;
    QString limiterText_, limiterTone_;
    telemetry::Tick limiterAt_{};
    QHash<QString, int> fwLimits_;
    quint64 fwLimitsGen_ = 0;
    qint64 fwLimitsAt_ = std::numeric_limits<qint64>::min() / 2;
    bool guardLimitsBusy_ = false;
    void refreshGuardLimits();
    void updateLimiter(std::optional<double> cpuC, std::optional<double> cpuW);
    QLabel *gpuHwKey_ = nullptr, *gpuHwValue_ = nullptr;
    enum class LivePhase { Idle, WaitingForTelemetry, ReadingDevices };
    LivePhase livePhase_ = LivePhase::Idle;
    std::shared_ptr<QObject> liveContext_; // one lifetime per visible session
    // dGPU row: runtime-PM state from sysfs, temperature from the EC. The
    // NVIDIA driver is never queried here (see hometab.cpp).
    QString dgpuRuntimeStatus_;        // <pci>/power/runtime_status of the NVIDIA dGPU
    std::optional<sensorincarnation::Identity> dgpuIdentity_;
    bool dgpuProbed_ = false;
    qint64 nextDgpuProbe_ = 0;
    void probeDgpu();
    void refreshGpuLive();
    QTimer *gpuLease_ = nullptr;       // wantGpuTemp(): stream kept while hidden until it fires
    // EC-side dGPU temperature (legion-ec-sensors root stream, while the tab is
    // visible or a wantGpuTemp() lease runs): the GPU temperature without asking the driver.
    QProcess *ecStream_ = nullptr;
    qint64 ecRetryAt_ = 0;
    int ecFailures_ = 0;
    qint64 ecStartedAt_ = 0, ecLastValidAt_ = 0;
    bool ecClosing_ = false;
    bool ecWorked_ = false;            // gave a reading at least once
    bool ecGaveUp_ = false;            // unsupported firmware / not authorized: don't retry
    void ecStreamFailed(bool error);
    void checkEcStream();
    bool sleeping_ = false;
    qint64 ecSuspendNs_ = -1;
    bool ecFresh() const;
    void invalidateEc();
    int ecGpuTemp_ = 0;                // °C, 0 = no reading
    qint64 ecAt_ = 0;                  // monotonic ms of the last EC reading
    void startLive();
    bool keepEcStream() const;
    void guardGpuTemperature();
    void startEcStream(bool interactive = false);
    void stopEcStream();
    // Extra EC readings on the same stream (firmware capability list permitting):
    // fan speeds where no fan hwmon exists, and the "charger too weak" verdict.
    bool ecFansWanted_ = false;
    QLabel *ecFansKey_ = nullptr, *ecFansValue_ = nullptr, *chargerKey_ = nullptr, *chargerValue_ = nullptr;
    void applyEcExtras(const QJsonObject &o);

    // Device box (battery charge mode, ideapad toggles, fan targets)
    QString chargeFile_, ideapadDir_, fanHwmon_;
    QComboBox *charge_ = nullptr;
    QSpinBox *chargeLimit_ = nullptr;      // charge_control_end_threshold, where a driver offers it
    QComboBox *chargeBehaviour_ = nullptr;  // charge_behaviour (auto / inhibit-charge / …)
    QString chargeLimitFile_, chargeBehaviourFile_;
    // The user changed the limit since it was last shown from the hardware. QSpinBox::editingFinished also
    // fires on every focus loss: without this a click into the box and away wrote the limit (50 % when it
    // was unreadable or below the box's range).
    bool chargeLimitEdited_ = false;
    void showChargeLimit(const QString &raw);
    QLabel *cameraSwitch_ = nullptr;
    QCheckBox *cameraNotify_ = nullptr;
    QProcess *cameraStream_ = nullptr;
    void startCameraStream();
    void stopCameraStream();
    void updateCameraDemand();
    std::optional<bool> cameraBaseline_;
    qint64 cameraRetryAt_ = 0;
    int cameraFailures_ = 0;
    QTimer *monitorTimer_ = nullptr;
    bool monitorVisible() const;
    QHash<QString, QCheckBox *> toggles_;
    QHash<QString, QCheckBox *> firmwareToggles_;
    quint64 firmwareToggleGen_ = 0;
    bool firmwareToggleReadPending_ = false;
    qint64 nextFirmwareToggleRead_ = 0;
    void refreshFirmwareToggles();
    bool fnLockInverted_ = false;        // IdeaPad Gaming: the EC bit is "F-keys primary"
    QString kbdLed_;                     // white keyboard backlight LED directory
    QComboBox *kbdBl_ = nullptr;
    struct FanRow { QString key; QLabel *rpm; QLineEdit *target; QCheckBox *autoBox; QCheckBox *maxBox; QPushButton *set; int max; dials::Rotor *rotor = nullptr; int min = 0; int knownTarget = -1; bool backToAuto = false;
                    std::optional<int> draftOver = {}; };  // the user is entering a speed; the target the hardware had when they began
    QList<FanRow> fans_;
    void setFanDraft(const QString &key, bool on);
    quint64 fanInfoGen_ = 0;
    qint64 fanInfoAt_ = -1, fanInfoSuspend_ = -1;
    // EC "Full Speed" flag: separate from fanN_target and persistent across
    // reboots (e.g. switched on in Windows). fullSpeedFile_ is empty when the
    // running kernel exposes no interface for it.
    QString fullSpeedFile_;
    bool fullSpeedPwm_ = false;          // pwm1_enable (0 = full) vs legion fan_fullspeed (1 = full)
    QCheckBox *fullSpeed_ = nullptr;
    QLabel *fanWarn_ = nullptr;
    std::optional<bool> fullSpeedOn_;    // the flag as last read; unset = unreadable
    int fullSpeedGuess_ = 0;             // consecutive polls that look like Full Speed
    // The RPM heuristic only means "firmware Full Speed" before this session has
    // written any fan target: after our own Max → Auto the EC resets the
    // targets to 0 while the fans are still spinning down, which looks the same.
    bool fanTouched_ = false;
    bool fullSpeedAtStart_ = false;      // detected before any write; sticky until the fans actually slow
    // WMAE fallback (Legion EC FNST via acpi_call): root-only, so the state is
    // cached and re-read through the helper only when the RPMs disagree with it.
    bool fullSpeedWmae_ = false;
    std::optional<bool> wmaeFullSpeed_;
    bool fsQueryPending_ = false;
    qint64 nextFsQueryAt_ = 0;
    void queryFullSpeed();
    void clearFullSpeed();
    // The Legion EC only returns fans to its own curve when every fan target is
    // 0: with any fan still manual, a fan set to 0 just keeps its last speed.
    void setFanAuto(const QString &key);
    int autoAllChoice_ = 0;
    // Fan guard: a fixed RPM switches the EC's own curve off. While any fan holds a manual
    // target below its maximum, the CPU (and EC GPU) temperature is checked every few seconds,
    // with the window hidden too; at the threshold every fan goes back to Auto.
    QTimer *fanGuard_ = nullptr;
    QSet<QString> lowManualFans_;         // fan keys with 0 < target < max
    void noteFanTarget(const QString &key, int rpm);
    void checkFanGuard();
    // The guard above ends with this process. A root helper holds the other end of a pipe meanwhile and returns
    // the fans to Auto if the pipe closes without a release: a crash or SIGKILL.
    HelperStream *fanWatch_ = nullptr;
    bool fanWatchFailed_ = false;  // it ended by itself: not started again until the next fan write
    void syncFanWatch(bool mayStart);
    void requestFanRecovery();
    bool fanRecovery_ = false;  // only cleared by verified all-Auto readback
    int fanRecoveryAttempts_ = 0;
    bool fanRecoveryKeepsFullSpeed_ = false;  // started by the guard while Full Speed held the fans at maximum
    bool fanRecoveryAlerted_ = false;         // the user was told of a problem: tell them when it is over
    int fanGuardMisses_ = 0;           // checks in a row without any temperature
    bool fanGuardBlind(bool readable);
    // "Max fans" mode: every fan at its maximum (or EC Full Speed on). The per-fan
    // controls are greyed out behind a banner; one button returns all to Auto.
    QLabel *maxBannerText_ = nullptr;
    QStackedWidget *fanActions_ = nullptr;
    QPushButton *maxBannerBtn_ = nullptr;
    QPushButton *fullSpeedOffBtn_ = nullptr;
    QPushButton *maxAllBtn_ = nullptr;
    QPushButton *fanRetryBtn_ = nullptr;
    void refreshFanLock();
    bool maxMode_ = false;
    bool maxModeEcFullSpeed_ = false;
    void setMaxMode(bool on, bool ecFullSpeed);
    void exitMaxMode();              // session memory: 0 ask, 1 all fans, 2 only this one
    bool deviceReadBusy_ = false, deviceReadAgain_ = false;
    quint64 deviceReadEpoch_ = 0;
    int devicePending_ = 0;
    quint64 deviceGen_ = 0;            // bumped when a device write starts and when it ends: a sweep started before that is stale
    QList<QPair<QString, QString>> deviceQueue_;  // writes clicked while one is in flight
};
