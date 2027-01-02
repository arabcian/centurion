#pragma once
// Scenes: one named state for the whole machine, built from the profiles the
// tabs already save — platform profile, firmware limits, CPU curve (Ryzen CO
// or Intel undervolt), NVIDIA curve, Optimizations preset, and an optional
// user command, plus the keyboard lighting profile/brightness and the screen brightness. A scene only *references* those profiles by name, so there is
// no second copy of any setting to drift out of sync.
//
// SceneEngine applies a scene step by step through the same root helpers the
// tabs use, strictly in dependency order (platform profile first: firmware
// limits only accept writes in Custom). It never opens dialogs — it runs from
// the tray and on power-source changes with the window hidden — and reports
// through finished(). Automatic switching watches the power source.
//
// Files (per user):
//   ~/.config/centurion/scenes/<name>.json
//   ~/.config/centurion/scenes.json      {"auto", "on_ac", "on_battery"}
#include "sceneapplysummary.h"
#include "scenepolicy.h"
#include "scenerules.h"
#include <QElapsedTimer>
#include <memory>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QVector>
#include <QObject>
#include <QStringList>
#include <functional>
#include <cstdint>
#include <optional>

class MainWindow;
struct FwAttr;
class QSocketNotifier;
class QTimer;
class QFileSystemWatcher;

namespace scenes {

/// One component of a scene.
struct Choice {
    enum Kind { Unchanged, Reset, Profile } kind = Unchanged;
    QString name;  // Profile only
    bool operator==(const Choice &) const = default;
};

struct Scene {
    QString name;
    QString platformProfile;       // empty = unchanged
    QMap<QString, int> firmware;   // firmware-attribute name → value; empty = unchanged
    Choice cpu, gpu, tuning;       // tuning Reset = restore originals
    int lightProfile = -1;         // keyboard lighting profile 1-6; -1 = unchanged
    int lightBrightness = -1;      // keyboard brightness 0-9; -1 = unchanged
    QVector<int> fanTable;         // Custom-mode EC fan table (10 levels, 1..10); empty = unchanged
    int fanFullSpeed = -1;         // EC fan boost (Full Speed): 1 on, 0 auto; -1 = unchanged
    int panelOd = -1;              // panel Over Drive: 1 on, 0 off; -1 = unchanged
    int kbdLevel = -1;             // white keyboard backlight level (ideapad LED); -1 = unchanged
    QJsonObject zone4;             // 4-zone RGB keyboard state (Lighting tab request fields); empty = unchanged
    double refresh = 0;            // internal panel refresh rate in Hz (current resolution); 0 = unchanged
    QString command;               // optional; run as the user, no shell
    int screenBrightness = -1;     // internal panel backlight 1-100 %, set after the command; -1 = unchanged
    QString shortcut;              // global shortcut that applies the scene (QKeySequence portable text, "Ctrl+Alt+1"); not a step
    QJsonObject studio{};
    bool operator==(const Scene &) const = default;
};

struct Rule {
    QString process, scene; // exact /proc comm; first matching rule wins
    bool gameMode = false; // any registered Feral GameMode client, optional comm filter
    bool operator==(const Rule &) const = default;
};

struct Auto {
    bool enabled = false;
    QString onAc, onBattery;       // scene names; empty = leave as is
    bool paused = false;           // no automatic scene changes (power source, login, game); manual Apply still works
    bool rulesEnabled = false;     // the app and game rules act (on AC power); independent of `enabled`
    QList<Rule> rules;             // any saved scene; first match wins
    bool onResume = false;         // after waking from suspend, reapply the scene for the current power source (needs `enabled`)
    bool operator==(const Auto &) const = default;
};

/// A request of a scene step that root runs only once the user has approved its exact values (unlock.rs).
struct ApprovalRequest {
    QString step;          // stepLabel() for the name on screen
    QJsonObject payload;   // without the routing flags ("scene", "approve", "hold")
    bool tested = false;   // approved by keeping a trial on the CPU page, not by applying the scene
};
/// Applies a saved NVIDIA profile; also what game mode sends without a scene.
QJsonObject gpuCurveRequest(const QString &name);

QString dir();
bool locked(const QString &name);
void setLocked(const QString &name, bool on);
/// The scene with everything it inherits. `origin`: which scene each of settings() comes from.
std::optional<Scene> resolve(const Scene &draft, QString *error = nullptr, QMap<QString, QString> *origin = nullptr);
/// What a scene sets, one entry per value: "platform_profile", "firmware/ppt_pl1_spl", "display/brightness", "studio/scale", …
QMap<QString, QJsonValue> settings(const Scene &s);
/// What a tracked apply (CO search) can run of a resolved scene: its classic components and the cosmetic
/// Studio keys (icon, color, exactColor, osd, seconds). Studio actions, policies, display modes, live effects, layers and
/// AMD trials need a normal apply.
Scene trackedSubset(const Scene &resolved);
/// The whole resolved scene can run as a tracked apply (nothing would be left out by trackedSubset).
bool trackable(const Scene &resolved);
QStringList cardOrder();
void setCardOrder(const QStringList &order);
bool validName(const QString &name);
QStringList names();
/// The read-only scene CO Search offers for testing offsets: the highest power level this computer offers below Custom's
/// own limits (Performance) and the "CO validation" preset (AMD). Not a file and not in names(): it cannot be edited,
/// deleted or chosen anywhere else. load() knows it.
QString coVerificationName();
/// `name` is a scene of the application, not one of the user's files.
bool builtin(const QString &name);
/// What the built-in scene is about to change, to put it back when the scene active before does not set it itself.
struct Before {
    QString platformProfile;  // empty = unknown
    Choice tuning;            // a preset by name, Reset = originals
    bool unnamedTuning = false;  // tuning without an approved preset was in effect: only the originals can come back
    bool known = false;
};
Before captureBefore();
std::optional<Scene> load(const QString &name);
QJsonObject sceneObject(const Scene &s);
QString shortcutRevision(const QString &name);
QJsonObject withShortcutRevision(const QString &name, QJsonObject scene);
bool save(const Scene &s, QString *err = nullptr);
bool remove(const QString &name);
/// Forgets the lock of a scene whose file was deleted outside the app: a new scene of that name starts unlocked.
void dropStaleLock(const QString &name);
/// An active GPU whose load the workload rule can read (gpu_busy_percent). The NVIDIA driver has no such file.
bool gpuLoadReadable();
/// centurion-display (internal-panel refresh rate and brightness; runs as the user).
QString displayTool();
/// The overlay of a scene with these options, whether they switch it on or not. Applies nothing.
void showOverlayExample(const QString &name, QJsonObject studio);
QString outcomeLabel(const QString &state);
/// How a step name reads on screen. The name itself stays English: the Execution Log and the policy compare it.
QString stepLabel(const QString &step);
Auto loadAuto();
bool saveAuto(const Auto &a, QString *err = nullptr);
QStringList runningRuleProcesses();
/// The process names of the registered Feral GameMode clients; nullopt = unknown (not "no games").
void queryGameModeClients(QObject *context, std::function<void(std::optional<QSet<QString>>)> done);

/// true = on mains (barrel or USB-C PD), false = on battery,
/// nullopt = cannot tell: the machine reports no power supplies, or a sysfs read
/// failed (the EC is busy answering _PSR/_BST during a profile or limit change).
/// A failed read is NOT "offline" -- treating it as such made the machine flip to
/// the battery scene for a moment while a scene was being applied.
/// `lenient` = read errors count as "offline" again (the engine falls back to
/// this only after the source has been unreadable for a long time).
/// confirmedOnline excludes the fallback inferred from battery status alone.
std::optional<bool> onAc(bool lenient = false, bool *confirmedOnline = nullptr);

/// Shared with centurion-gamemode ($XDG_RUNTIME_DIR/centurion/scene.json):
/// the active scene, whoever applied it, and the game-launch bookkeeping.
QString activeScene();
/// The active scene's last apply had a failed step: it is only partly in effect.
bool activeScenePartial();
/// Studio options centurion-gamemode cannot apply, so a game scene leaves them out (its window_only(): keep them equal).
QStringList windowOnly(const Scene &resolved);
/// Game sessions currently holding game mode (tune-helper's state).
int gameSessions();

/// A scene apply (here or in centurion-gamemode), a CO search or a calibration is running: a power mode change now is
/// part of it, not somebody's choice.
bool profileInUse();

/// centurion-boot-guard state (/var/lib/centurion/boot-guard.json):
/// non-empty reason = boot presets paused after a crashed boot.
QString bootGuardReason();
/// Login guard: the automatic scene at login is paused because the last
/// login's scene apply was followed by a crash. Empty = not paused.
QString loginGuardReason();
void resumeLoginGuard();

} // namespace scenes

class SceneEngine : public QObject {
    Q_OBJECT
public:
    void pushScene(const QString &name);
    void popScene();
    explicit SceneEngine(MainWindow *win);
    /// powerSupplyEvent() is emitted (the kernel event socket could be opened).
    bool watchesPowerSupplies() const { return uevFd_ >= 0; }

    /// Applies a saved scene. While one is running, the latest request is
    /// queued and runs right after (an AC flip mid-apply is never lost).
    /// `trigger` says why (manual, tray, shortcut, dbus, power: AC, resume: battery, ...); kept with the apply record.
    void apply(const QString &name, const QString &trigger = QStringLiteral("manual"));
    // Starts only when idle; no name-based matching or replaceable pending request.
    // Callback reports the main transaction outcome (deferred GPU work is separate).
    // A scene that is not scenes::trackable is refused, except when `restoring`: then its trackedSubset runs.
    // `before` (restoring): applied too where the scene leaves it open. With it, `name` may be empty: no scene was
    // active, and none is afterwards.
    bool applyTracked(const QString &name, std::uint64_t cpuLease,
                      std::function<void(const QString &outcome, bool ok)> done, bool restoring = true,
                      const scenes::Before &before = {});
    /// Dry run: one line per component of what applying `s` would do here, read-only (nothing is written).
    /// "✗ " = would fail or be skipped, "⚠ " = conflict or cannot be undone.
    QStringList preview(const scenes::Scene &s) const;
    // Same requested-step selection as start(); no execution or command launch.
    QList<QStringList> orderedPreview(const scenes::Scene &s) const;
    /// The approvals a resolved scene needs, as start() would send them now. `attributes` = FwattrTab::discover().
    QList<scenes::ApprovalRequest> approvalRequests(const scenes::Scene &s, const QVector<FwAttr> &attributes) const;
    QString sourceDryRun(bool onAc, bool calibrating, bool game, bool busy, bool sameTarget) const;
    bool busy() const { return busy_; }
    bool operationActive() const;
    QString lastOutcome() const { return lastOutcome_; }
    /// Why the last (or running) apply started, and the latest state of each of its components.
    QString lastTrigger() const { return trigger_; }
    /// Transaction id of the last (or running) apply: lastComponents() belong to it.
    QString lastTransaction() const { return transactionId_; }
    const sceneapplysummary::Summary &lastComponents() const { return summary_; }
    /// Active scene (applied by the GUI or by centurion-gamemode at game start/exit).
    QString active() const { return scenes::activeScene(); }

    scenes::Auto autoConfig() const { return auto_; }
    /// The app and game rules, for the Scenes page: `scene` / `base` while a rule's scene is active (or the scene
    /// a hold is about), `detail` the reason of Hold::Unusable.
    struct RuleStatus {
        scenerules::Hold hold = scenerules::Hold::None;
        QString scene, base, detail;
        bool active = false;  // a rule's scene is in effect
        bool operator==(const RuleStatus &) const = default;
    };
    RuleStatus ruleStatus() const;
    /// ruleStatus() in one line.
    QString ruleStatusText() const;
    /// The platform profile temperature control lowered the active scene to; empty = not lowered.
    QString coolingProfile() const { return adaptiveProfile_; }
    /// Persists settings and applies the matching scene when they are switched on.
    bool setAuto(const scenes::Auto &a, QString *err = nullptr);
    bool paused() const { return auto_.paused; }
    bool setPaused(bool on, QString *err = nullptr);
    std::optional<bool> powerSource() const { return ac_; }
    /// Applies a saved CPU profile from its file (no tab editor, no dialogs); `done(ok, message)`.
    void applyCpuProfile(const QString &name, bool fromScene, std::function<void(bool ok, const QString &msg)> done,
                         std::uint64_t cpuLease = 0, const QString &requestedMode = {});

Q_SIGNALS:
    void started(const QString &name);
    void transactionState(const QString &id, const QString &scene, const QString &step, const QString &state, const QString &detail);
    void stepState(const QString &step, const QString &state, const QString &detail);
    /// `log` holds one line per component, failures prefixed with "✗".
    void finished(const QString &name, bool ok, const QStringList &log);
    void powerSourceChanged(bool onAc);
    /// The kernel reported a change of some power supply (charger, battery, USB-C port); bursts are joined.
    void powerSupplyEvent();
    void pausedChanged(bool paused);
    void ruleStatusChanged();
    /// The active scene was changed from outside the GUI (centurion-gamemode PRE/POST/SCENE): `game` = it is a game scene.
    void activeSceneChanged(const QString &name, bool game);
    void activeScenePartialChanged();
    void externalSceneFinished(const QString &name, bool game, bool ok, const QString &detail);

private:
    using Done = std::function<void(bool ok, const QString &msg)>;
    QList<scenepolicy::StackEntry> stack_;
    QString stackGeneration_;
    bool workloadRetry_ = false;  // the last apply was a workload switch that did not complete: Return takes its way back first
    void policyTick();
    QElapsedTimer dwell_;
    QString dwellKey_, adaptiveProfile_, workloadBase_, workloadTarget_;
    QJsonObject policy_, activeStudio_;
    QTimer *policyTimer_ = nullptr;
    QString activeGeneration_, baseProfile_;
    bool policyAllowed() const;
    qint64 lastPolicyMs_ = -1;
    bool policyReading_ = false;
    int previousBrightness_ = -1;
    QString brightnessDevice_;
    void acceptMetrics(const QString &generation, double cpu, int gpu, int battery, int load, bool gpuAsleep);
    void commitStudio(const QString &previous, bool success);
    void enqueueHook(const QString &phase, const QString &command);
    void launchCommand(const QString &command, QJsonObject request, bool gameBlocks, Done done);
    void enqueueChecks(const scenes::Scene &scene, QString before);
    // The steps enqueueChecks() adds: what was set is read back, and after a failure put back.
    void verifyPower(const scenes::Scene &s, Done done);
    void verifyFan(bool want, Done done);
    void verifyDisplay(const scenes::Scene &s, Done done);
    void verifyBrightness(int want, Done done);
    void recoverPower(const QString &before, const QString &want, Done done);
    void recoverBrightness(int want, Done done);
    using Step = std::function<void(Done)>;

    void applyScene(const QString &name, const QString &trigger, const QString &expectedGeneration = {});
    void start(const scenes::Scene &s, const QString &expectedGeneration = {});
    // start() in parts: each adds one step of the scene, in the order start() calls them.
    void waitForLock(const scenes::Scene &s, const QString &expectedGeneration);
    void rejectStart(const scenes::Scene &s, const QString &expectedGeneration);
    void addBrightnessCapture();
    void addHookApprovals(const scenes::Scene &s);
    void addFanBoost(const scenes::Scene &s);
    void addPowerProfile(const scenes::Scene &s);
    void addFanBoostCheck(const scenes::Scene &s);
    void addFirmwareLimits(const scenes::Scene &s);
    void addRyzenCurve(const scenes::Scene &s);
    void addIntelUndervolt(const scenes::Scene &s);
    void skipCpuTuning();
    void addGpuCurve(const scenes::Scene &s, bool cpuStep);
    void addOptimizations(const scenes::Scene &s);
    void addFanCurve(const scenes::Scene &s);
    void addSpectrumLighting(const scenes::Scene &s);
    void addZone4Lighting(const scenes::Scene &s);
    void addKeyboardLight(const scenes::Scene &s);
    void addPanelOverDrive(const scenes::Scene &s);
    void runDisplay(const QStringList &args, Done done);
    void addAmdGpu(const scenes::Scene &s);
    void addLiveEffect(const scenes::Scene &s);
    void addDisplaySteps(const scenes::Scene &s);
    void addCommand(const scenes::Scene &s);
    void addScreenBrightness(const scenes::Scene &s);
    void addStep(const QString &what, Step step);
    void addSoftStep(const QString &what, Step step);
    void emitStep(const QString &step, const QString &state, const QString &detail = {});
    void confirmSteps(const QStringList &steps);
    void next();
    void finish();
    void pollPower(bool timerTick = false);
    void commitPowerChange(bool onAc);
    bool cpuTrialActive() const;
    void catchUpSource();
    void runQueued();
    void retunePoll();
    void watchUevents();
    void watchSceneState();
    void externalStateChanged();
    void adoptScene();
    void checkGameEnd();
    void recoverGameScene(const QString &generation, bool orphan);
    void armVerify();
    void verifyPass();
    void retuneResume();
    void resumeTick();
    bool armResumeFd();
    void resumePass();
    void applyForSource(bool onAc, const QString &why = QStringLiteral("power"), const QString &expectedGeneration = {});
    void startupApply();
    void ruleTick();
    void retuneRules();
    scenerules::Hold ruleBlocked() const;
    void setRuleHold(scenerules::Hold why, const QString &scene = {}, const QString &detail = {});
    void dropRuleSamples();
    void releaseRule();
    void storeRuleOwner();
    bool ruleHolds() const;
    bool startRule(const QString &scene, const QString &base, bool restore, const QString &generation);
    QString armLoginGuard(QString *why);
    void clearLoginGuard(const QString &attempt);
    void requestRuleGameMode();
    void requestRuleProcesses();
    bool ruleProcessPending_ = false, ruleProcessFailed_ = false;
    std::optional<QSet<QString>> ruleProcesses_;
    QElapsedTimer ruleProcessSample_;
    quint64 ruleObservationEpoch_ = 0;
    bool ruleGamePending_ = false, ruleGameFailed_ = false;
    std::optional<QSet<QString>> ruleGameProcesses_;
    QElapsedTimer ruleGameSample_, ruleDecisionSample_;
    QString ruleSampleGeneration_;
    QTimer *ruleTimer_ = nullptr;
    scenerules::Owner ruleOwner_;    // the rule scene in effect; also in scene.json ("rule_owner") for a restart
    QString ruleOwnerGeneration_;
    QString ruleCandidate_;          // the last decision, and how many times in a row it came out
    int ruleReads_ = 0;
    QString ruleDeclined_;           // not tried again until its app closes, and why
    scenerules::Hold ruleDeclinedWhy_ = scenerules::Hold::ByHand;
    bool ruleAfterGame_ = false;     // Game Launch had the machine: the next change of scene is its own
    QString rulePendingBase_;
    bool rulePending_ = false, rulePendingRestore_ = false;
    int ruleReturnTries_ = 0;
    QElapsedTimer ruleReturnDelay_;
    scenerules::Hold ruleHold_ = scenerules::Hold::None;
    QString ruleHoldScene_, ruleHoldDetail_;
    RuleStatus ruleShown_;
    QString guardAttempt_;           // the login guard record this engine armed
    bool guardIsRule_ = false, guardWired_ = false;
    void gpuDeferredFire();
    void resumeDeferredGpu();
    void recordDeferredGpu(const QString &id, const QString &scene, const QString &state, const QString &detail);
    void watchLiveEffect(const QString &id);
    void endLiveWatch(const QString &state, const QString &detail);
    QString liveTransaction_, liveScene_, liveEffect_;  // the Reactive step waiting for its stream
    QMetaObject::Connection liveStarted_, liveFailed_, liveChanged_;
    void helper(const QString &name, const QJsonObject &req, Done done,
                std::function<QString(const QJsonObject &)> describe = {}, std::uint64_t cpuLease = 0);

    MainWindow *win_;
    struct TransactionStep { QString name; Step apply; bool canTriggerRecovery = true; };
    QList<TransactionStep> steps_;
    QString priorScene_;
    QStringList log_;
    // Keep scene-write.lock across asynchronous steps and terminal publication.
    std::shared_ptr<void> transactionLock_;
    bool ok_ = true, busy_ = false;
    // Lighting steps and the commands around a scene (all hooks except "before") make the apply partial (folded into ok_ / incomplete_ in finish()), but never cancel the deferred GPU curve.
    bool lightingFailed_ = false, lightingIncomplete_ = false;
    std::uint64_t trackedCpuLease_ = 0;
    std::function<void(const QString &, bool)> trackedDone_;
    QString current_, pending_;
    QString trigger_, nextTrigger_, pendingTrigger_;
    sceneapplysummary::Summary summary_;
    QString recoveryKey_;
    int recoveryAttempts_ = 0;
    QElapsedTimer recoveryDelay_;
    QString transactionId_, gpuDeferTransactionId_, lastOutcome_;
    QString stepDisposition_;
    bool incomplete_ = false;
    bool windowPartial_ = false;  // a thermal step on a scene whose window-only options were left out: it stays partial
    bool recoveryNeeded_ = false;
    int deferredInFlight_ = 0;
    bool startupPending_ = false;  // login scene waiting for the first readable power source
    bool loginAfterCalibration_ = false;
    QString deferredGeneration_;
    bool deferred_ = false;  // a power-source switch waiting for the game to end
    bool orphanPruneActive_ = false;
    bool calDeferred_ = false;  // a switch waiting for centurion-calibrate to release its hold
    // The running apply was started by the user (Scenes tab, tray): its gated steps carry "approve", so root records
    // their values as approved (crates/centurion-helpers/src/unlock.rs). Automatic applies only reuse approved values.
    bool approveSteps_ = false;
    int confirmedOffset_ = 0;  // the lowest Curve Optimizer offset the user accepted for the apply being started
    bool nextAuto_ = false, pendingAuto_ = false, autoApply_ = false;  // the apply being started / queued / running came from automatic switching
    QString applyExpect_, scenePowerExpect_;  // profile ruleTick observed before an automatic write; handed to the helper as "expect"
    QString expectedProfile_;   // platform profile of the scene that was just applied ("" = scene does not set one)
    int verifyTriesLeft_ = 0;
    QTimer *verify_ = nullptr;  // re-checks the profile a few seconds after an automatic switch (the EC can override it late)
    // GPU curve profile of the scene being applied: written GPU_DEFER_MS after the scene, not as one of its steps.
    scenes::Choice deferGpu_;                                   // set by the running apply's GPU step (a reset only while the GPU sleeps)
    QString gpuDeferBlocker_;                                   // first unsafe prerequisite, not every partial component
    scenes::Choice gpuDeferChoice_;
    QString gpuDeferScene_;
    bool gpuDeferAuto_ = false;
    bool gpuDeferApprove_ = false;  // approveSteps_ of that apply
    int gpuDeferBusyRetries_ = 0, gpuDeferTrialWaits_ = 0;
    bool gpuDeferSleeping_ = false;  // the curve waits for the GPU to wake up, however long that takes
    qint64 gpuDeferSince_ = 0;  // TrialBar::nowMs() when the curve was put off
    QString gpuDeferTrigger_;  // trigger_ of the apply that left the GPU curve pending
    QTimer *gpuDefer_ = nullptr;

    scenes::Auto auto_;
    QTimer *powerTimer_;
    std::optional<bool> ac_, candidate_;
    // Power-source debounce is by TIME, not by number of reads: uevents call pollPower() in bursts
    // (ACAD + BAT0 + UCSI within a few ms), which used to satisfy a "2 reads" debounce instantly.
    QElapsedTimer candidateClock_, unknownClock_, clock_;
    QTimer *debounce_ = nullptr, *uevTimer_ = nullptr, *flapRelease_ = nullptr;
    QVector<qint64> flips_;   // clock_ times of recent committed power-source changes
    bool flapHold_ = false;   // source keeps flipping: automatic switching is held until it settles
    bool sourcePending_ = false;  // a source change was blocked (CO search, CPU trial, game recovery): apply it afterwards
    QElapsedTimer lockWait_;      // how long the current request has waited for the scene write lock
#ifdef CENTURION_HOME_TEST
    static constexpr int LOCK_WAIT_MAX_MS = 1000;
#else
    static constexpr int LOCK_WAIT_MAX_MS = 30000;
#endif
    int gameGoneReads_ = 0;
    bool sawGameScene_ = false;
    bool gameTookOver_ = false;  // an automatic switch gave way to a starting game
    QFileSystemWatcher *stateWatch_ = nullptr;  // $XDG_RUNTIME_DIR/centurion: scene.json is replaced by rename
    QTimer *stateTimer_ = nullptr;
    QString seenActive_;                        // last active scene this engine knows about (own applies and external ones)
    bool seenPartial_ = false;
    QString seenExternalResult_;
    int uevFd_ = -1;  // uevent socket; -1 → poll at the fast cadence as before
    QTimer *resumeTick_ = nullptr, *resumePass_ = nullptr;  // suspend detector / reapply passes after a wake
    // Wall-clock-set notification (timerfd): the kernel raises it on every resume, so the detector
    // sleeps instead of ticking. -1 / nullptr (no timerfd): the 2 s tick as before.
    int resumeFd_ = -1;
    QSocketNotifier *resumeNotifier_ = nullptr;
    long long bootOffsetNs_ = -1;  // CLOCK_BOOTTIME - CLOCK_MONOTONIC at the last tick; it grows by the time spent suspended
    int resumePassesLeft_ = 0;
};
