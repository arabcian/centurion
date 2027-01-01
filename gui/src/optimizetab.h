#pragma once
namespace onscreen { class PollPause; }
// Optimizations tab — the GUI for tune-helper / centurion-gamemode.
//
// Every row comes from `tune-helper {"op":"describe"}` (run unprivileged: the
// helper only reads), so the tab never hard-codes a sysfs path. A row is
// [include] [name] [current] [editor] [↺]; "include" decides what goes into
// Apply and into a saved preset. Presets live in
// ~/.config/centurion/tune-presets/<name>.json, the same files
// centurion-gamemode reads for Lutris/Steam, so "Use for games" is the whole
// integration. Built-in presets are templates in code; they are copied to a
// user file the moment they are chosen for games or for boot.
#include <QJsonArray>
#include <QHash>
#include <QSet>
#include <QJsonObject>
#include "presetapprovals.h"
#include "tuneplan.h"
#include "tunerefusal.h"
#include <QMap>
#include <QPointer>
#include <QProcess>
#include <QStringList>
#include <QWidget>
#include <functional>
#include <optional>

class QAction;
class QEvent;
class QCheckBox;
class QComboBox;
class QFrame;
class QGridLayout;
class QTabBar;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class SceneEngine;
class Int64SpinBox;
class QTableWidget;
class QTabWidget;
class QTimer;
class QVBoxLayout;
namespace optimizestudio { class Page; }

/// Whether two presets hold the same values: a number or switch equals its text form (60 and "60", true and "1").
bool sameVerificationValues(const QJsonObject &a, const QJsonObject &b);

class OptimizeTab : public QWidget {
    Q_OBJECT
public:
    explicit OptimizeTab(QWidget *parent = nullptr);
    ~OptimizeTab() override;

    /// Built-in and user presets, as shown in the combo (tray menu).
    QStringList presetNames() const;
    QString presetDisplayName(const QString &name, bool *approved = nullptr) const;
    /// The same about an entry that shows the plain name: why it cannot be applied, or that a built-in one was changed.
    QString presetNote(const QString &name, bool *approved) const;
    /// What is open on this page, for the history of the window; empty while the page has no rows yet.
    QJsonObject place() const;
    void openPlace(const QJsonObject &place);  ///< shows it again; writes nothing and drops nothing that waits
    void setSteps(bool back, bool forward);    ///< whether there is a place to go to
    /// Read-only focus request, also supported before first describe.
    void navigateSetting(const QString &key);
    /// The System tools page that has the setting ("network", "storage", "kernel"); empty: this tab.
    static QString homeOf(const QString &key);
    /// Saved or built-in preset by name (file I/O only, no UI); {} if unknown.
    static QJsonObject presetObject(const QString &name);
    /// A scene was deleted: drop it as the game scene (tune.json), so centurion-gamemode is not sent to a missing scene.
    void forgetGameScene(const QString &name);
    enum class NamedApply { Started, Unavailable, Declined };
    /// Load + apply as a manual change. Unavailable if busy or unknown; Declined if the user did not accept a
    /// high-risk Autotune preset. confirmRisk=false: put back a preset that was already applied (drift watch).
    NamedApply applyNamedPreset(const QString &name, bool confirmRisk = true);
    /// tune-helper, run as the user for "describe" (DriftWatch).
    static QString helperPathForDescribe();
    /// A built-in preset's values for this CPU's vendor ("CO validation" for the CPU test); {} if there is none.
    static QJsonObject builtinValues(const QString &name);
    /// Drift banner (DriftWatch): settings changed by something else since Centurion applied them.
    void setDrift(const QStringList &lines, const QString &culprits, std::function<void()> reapply);
    void restoreAll(bool confirm = true);
    /// Page with the rows of one System tools home (network / storage / kernel): the rows neither
    /// calibration nor Autotune touch. Same rows, presets and restore as the tabs here; created
    /// once, refilled whenever the rows are rebuilt.
    QWidget *homePage(const QString &home);
    /// Pauses Scenes, then writes every knob to the value centurion-boot-guard captured at boot (calibration baseline).
    void returnToBootDefaults();
    void setSceneEngine(SceneEngine *eng) { scenes_ = eng; }
    bool busy() const { return busy_ || autoRunning_; }
    bool tuningActive() const { return active_; }
    QString gamePreset() const;
    struct GameLaunch { QString scene; bool detectLaunchers; };
    static GameLaunch gameLaunch();
    bool saveGameLaunch(const GameLaunch &before, const GameLaunch &after, QString *error);
    /// The root-owned approved copy of `name` exists and still holds `values`.
    /// In words; empty for a preset without an approved copy. `fresh`: the copy is what the preset holds now.
    QString approvalBadge(const QString &name, bool *fresh) const;
    static bool storeFresh(const QString &name, const QJsonObject &preset, QByteArray *storeBytes = nullptr);
    void reviewPreset(const QString &name);
    void setPresetApprovalCheck(bool running, bool complete);
    /// Presets (and the startup copy) that wait for approval, judged by the latest presetapprovals::check().
    /// `sceneUse`: preset name -> scenes that use it. Built-in presets nobody edited or uses are left out.
    QList<presetapprovals::Waiting> waitingApprovals(const QMap<QString, QStringList> &sceneUse) const;
    /// The GPU profile a game start applies when no scene is chosen for games; empty: none.
    static QString gameGpuProfile();
    /// How many scenes and other profiles wait besides waitingApprovals(): only root can tell (MainWindow::collectApprovals).
    void setOtherApprovals(int count);
    int otherApprovals() const { return otherApprovals_; }
    /// presetapprovals::Actions::approve: unlocks first when needed, then shows every value and approves without applying.
    void approveWaiting(QWidget *over, const QStringList &names, std::function<void(const QString &error)> done);

    static bool inBytes(const QString &key) { return key == QLatin1String("vm.dirty_bytes") || key == QLatin1String("vm.dirty_background_bytes")
                                                            || key.endsWith(QLatin1String("_mem_limit_bytes")); }
    static bool validPresetName(const QString &n);
    static QString presetsDir();
    static QString configFile();

Q_SIGNALS:
    /// Optimizations → Game launch "Detect games started from Heroic and Bottles" toggled.
    void detectLaunchersChanged(bool on);
    void presetApprovalCheckRequested();
    void waitingApprovalsRequested();
    void approvalCountRequested();  ///< the Presets view was opened: count what waits again
    void sceneRequested(const QString &name);  ///< show this scene on its page
    void settingRequested(const QString &key); ///< show this setting, on this page or in System tools
    void attentionRequested();                 ///< this page waits for an answer: bring the window up
    void moved();                              ///< another view, group or preset may be open now: see place()
    void stepRequested(int delta);             ///< back (-1) or forward (1) through the places the window remembers

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    static constexpr const char *GROUPS[] = {"CPU", "Memory", "Scheduler", "Storage", "Network", "Devices", "Power", "Stability"};
    friend class optimizestudio::Page;
    QPushButton *back_ = nullptr, *forward_ = nullptr;  // beside the key that applies
    optimizestudio::Page *studio_ = nullptr;  // the Experimental face of this tab; Classic has none
    bool settingsShown() const;
    static bool onBattery();
    onscreen::PollPause *pause_ = nullptr;
    struct Option { QString value, label; };
    struct Row {
        QString key, group, label, help, kind, current, draftIdentity;
        QString storageTarget, storageInstance;
        QString home;      // System tools page that shows this row instead ("network", "storage", "kernel"; "" = this tab)
        QString conflict;  // another daemon fights this row (irqbalance vs irq.affinity)
        QList<Option> options;
        qint64 min = 0, max = 0;
        bool available = false, debugfs = false;
        // What the full describe says of the setting beyond its value; a light one leaves it as it is.
        int risk = 0;             // tuneplan::Risk, the highest any of its values has
        QJsonObject riskWhen;     // the values that is for (tuneplan::riskOf)
        bool hotplug = false;
        QString riskWhy, unit;    // unit: of a plain number
        QJsonValue step;          // a number, or "pow2"
        QJsonObject limits;       // {"min", "max", "by"}: what holds at this moment, within min and max
        QJsonObject blocked;      // {"code", "needs"}: why it cannot be set now
        QJsonArray confirmed, suspects;  // risky values the user kept here, and values the computer went down with
        QStringList off;          // choices this kernel does not take: shown, not to be chosen
        bool risky() const { return risk >= tuneplan::High; }
        int riskOf(const QJsonValue &value) const { return tuneplan::riskOf(risk, riskWhen, value); }
        bool rootOnly = false;    // the file can be seen by all and read by root only; `debugfs` is set for it too
        QJsonObject effects;      // what a change is expected to do (effectadvice.h); empty for most rows
        bool userSwitch = false;  // radio on/off (rf.*): never filled in from the boot snapshot
        bool storageBound = false;
        bool touched = false;  // user edited the editor since the last sync
        bool open = false;     // "mixed" was chosen: nothing is written for this row, its narrower rows decide
        QString liveTip;       // more about the live value: files, garbage collection, the NPU
        QString shadowedBy;    // label of the checked global row that covers this one (tune::SHADOWS)
        QCheckBox *include = nullptr;
        QLabel *name = nullptr, *cur = nullptr, *bootValue = nullptr, *baseline = nullptr, *viewState = nullptr;
        bool cached = false;
        QComboBox *filter = nullptr;
        QGridLayout *grid = nullptr;
        QWidget *stripe = nullptr, *target = nullptr;  // target: the storage "verify" button
        int gridLine = -1;
        QComboBox *combo = nullptr;
        Int64SpinBox *spin = nullptr;  // 64-bit: dirty limits exceed INT_MAX
        QPushButton *revert = nullptr;
        // The widgets above exist once the row's page was built (buildSection): a row on a page
        // nobody opened has none, and is never checked or edited until it is built.
        int section = -1;
        QJsonObject last;  // latest describe entry, for building the widgets later
    };
    // One page of rows: an Optimize group tab, or a System tools page (home).
    struct RowSection {
        QString group, home;
        QWidget *page = nullptr;
        QGridLayout *grid = nullptr;
        bool built = false;
    };

    void buildUi();
    QWidget *buildLaunchPage();
    void refresh(bool fromPoll = false);
    void refreshDebugfs();
    bool debugfsRefreshing_ = false;
    void onDescribe(const QJsonObject &d, bool light = false);
    void buildRows(const QJsonArray &rows);
    void buildSection(int index);
    QWidget *makeEditor(Row &r, QWidget *page);
    void buildAllRows();
    bool editable(const Row &r) const;
    static bool ccdRole(const QString &key);
    static QString shortLabel(const Row &r);
    static QString rowPart(const QString &group, const QString &home, const QString &key);
    static bool isBuiltin(const QString &name);  // and nobody edited it
    QString includeTip(const Row &r) const;
    bool focusSettingKey(const QString &key);
    static void revealRow(const Row &r);
    static void readFacts(Row &r, const QJsonObject &o);
    QString pendingNavigationKey_;
    void updateRow(Row &r, const QJsonObject &o);
    void updateStateBanner();
    class QFrame *driftBar_ = nullptr;
    QLabel *driftText_ = nullptr;
    std::function<void()> driftReapply_;
    void updateLaunchPreview();
    void updateGameSceneNote();
    void saveUndervolt();
    static QString draftFile();
    static QString autotuneHistoryPath();
    static QString tuneJournalPath();
    void draftWorkspace();
    void restoreStartupDraft();
    bool startupDraftChecked_ = false;
    QString startupDraftNotice_;
    void sourceWorkspace();
    void showTransactionJournal();
    void showAutotuneHistory();
    void showSemanticDiff();
    void showFrametimePair();
    QString draftFingerprint() const;

    static bool validFor(const Row &r, const QString &v);
    /// A clock cap above what the CPU can do means "no cap": the CPU's highest clock.
    static bool clampsAbove(const Row &r) { return r.key.startsWith(QLatin1String("cpu.max_freq")); }
    QString editorValue(const Row &r) const;
    QString canonicalCcd(const QString &v) const;
    bool setEditorValue(Row &r, const QString &v);
    bool differs(const Row &r) const;
    void markRow(Row &r);
    void updateRowPresentation(Row &r);
    void setReadbackStale(bool stale);
    QString changePreview(const QJsonObject &values, bool forBoot) const;
    /// Greys out (and unchecks) every row a checked global row covers (describe "shadows").
    void applyShadows();
    /// Checking `key` at `value` would shadow one of `keys`.
    bool wouldShadow(const QString &key, const QString &value, const QSet<QString> &keys) const;
    Row *row(const QString &key);

    QJsonObject collectValues() const;
    QJsonObject valuesToApply(const QString &home = {}) const;  // what Apply takes: home as in applySelected()
    QJsonObject collectRun() const;
    void loadRun(const QJsonObject &run);
    void loadGameRun();
    std::optional<QJsonObject> savedRun_;  // the launch page as the game preset holds it
    QString runPreset_;
    /// How a preset's rows were filled by loadPresetObject.
    struct Fill { int preset = 0, boot = 0, live = 0, unchecked = 0, radios = 0; };
    /// Loads a preset into the rows. With `fillDefaults` every row the preset leaves out is checked
    /// too, at its boot-guard default (bootValueFor): a preset then describes the whole state, not
    /// just the rows it changes. Returns the number of rows the preset itself set.
    int loadPresetObject(const QJsonObject &p, QStringList *skipped, bool fillDefaults = true, Fill *fill = nullptr);
    /// `values` plus every other available row at its boot-guard default (bootValueFor).
    QJsonObject selectedStorage(const QJsonObject &values, bool instances = false) const;
    QJsonObject withBootDefaults(const QJsonObject &values) const;
    /// Value for a row a preset leaves out: the one centurion-boot-guard captured early in this boot
    /// (/var/lib/centurion/defaults.json, `defs`); for a row the snapshot does not hold, the live
    /// value while Centurion has not changed it (*live = true). Empty: nothing trustworthy.
    QString bootValueFor(const Row &r, const QJsonObject &defs, bool *live = nullptr) const;
    /// Every change of tune.json: a file that cannot be read is left as it is, and `error` says so.
    static bool editConfig(const std::function<void(QJsonObject &)> &edit, QString *error);
    /// Writes an on / off setting of the game start (absent = off); a failure is shown, and false comes back.
    bool setConfigFlag(const QString &key, bool on);
    /// The "values" object of the boot-guard snapshot ({} when it was never captured), without the
    /// radio switches (snapshots from older versions hold rf.wlan = 0, captured before the Wi-Fi was up).
    static QJsonObject bootDefaults();
    QString fillSummary(const Fill &f) const;
    bool writeUserPreset(const QString &name, const QJsonObject &p, QString *err = nullptr);

    void reloadPresets(const QString &select = {}, bool poll = false);
    void loadSelected();
    void saveAs();
    /// Asks for a name to save a preset under. Empty: cancelled, not a valid name, not to be overwritten, or locked meanwhile.
    QString askPresetName(const QString &title, const QString &suggested, quint64 session);
    /// Writes the preset, selects it and asks for its approval; `approved` runs after that.
    void storePresetAs(const QString &name, const QJsonObject &preset, std::function<void()> approved);
    void deleteSelected();
    void useForGames();
    void setBoot(const QString &home = {});  // home: add only that page's checked rows to the stored boot preset
    void clearBoot();
    /// The boot preset is persistent; row checkboxes are transient selection state.
    void updateHomeBootStatuses();
    void loadHomeBootValues(const QString &home);

    // Autotune: tune-helper {"op":"autotune"} profiles the hardware and
    // returns a preset for the chosen base (see centurion_helpers::autotune).
    void runAutotune(bool exploreOnly = false);
    void cancelAutotune();
    /// What the next search for `goal` is told besides the goal: its weights, the power profile, the depth.
    QJsonObject autotuneOptions(const QString &goal) const;
    /// Makes these the weights of the goal; what equals its default is not stored.
    static void storeAutotuneWeights(const QString &goal, const QJsonObject &weights);
    /// Per-goal objective weights (QSettings autotune/weights/<goal>); empty = goal defaults.
    QJsonObject autotuneWeights(const QString &goal) const;
    /// All nine, in the order of the weights window: the user's own, else the goal's default.
    QList<double> goalWeights(const QString &goal) const;
    void editAutotuneWeights();
    void showAutotuneWeights();
    bool weightsPending_ = false;
    void showAutotuneReport(const QJsonObject &d, const QStringList &notLoaded, bool exploreOnly = false);
    // Its parts (optimizetab_report.cpp).
    void reportSummary(QVBoxLayout *v, const QJsonObject &d, bool exploreOnly) const;
    static void reportWeightsUsed(QVBoxLayout *v, const QJsonObject &d);
    static QString reportTip(const QJsonArray &traceArr, const QString &reason, const QJsonObject &reportWeights, const QJsonObject &nowWeights);
    QStringList reportFacts(const Row &r, const QJsonObject &decision, double penalty, bool known, bool changes) const;
    void keepOnlySelected(QDialog &dlg, QTableWidget *table, const QJsonObject &values, const QJsonObject &initialSelection);
    int reportRecommendations(QDialog &dlg, QVBoxLayout *v, const QJsonObject &d, const QStringList &notLoaded, bool exploreOnly);
    void reportPredictions(QDialog &dlg, QVBoxLayout *v, const QJsonObject &d, bool &rerun) const;
    void reportFoot(QVBoxLayout *v, const QJsonObject &d, const QStringList &notLoaded, bool exploreOnly, int changing);
    /// The calibration menu, for now or for the next boot (tune-helper calibrate_now / calibrate_on_boot).
    void openCalibration(bool atBoot);
    void startCalibration(QJsonObject req);
    void watchCalibration(const QString &id);
    void stopCalibrationNow();
    void verifyPresetNow();
    void verifyPreset(const QString &name);
    void startPresetVerification(const QString &name, const QJsonObject &values, const QJsonObject &criteria);
    void showVerificationHistory();
    /// Status line of a scheduled / running / finished boot calibration (world-readable files, no helper call).
    void refreshCalibrationStatus();
    void fillAutotuneContexts();
    void importFieldData();

    void applySelected(const QString &home = {});  // home: only that page's checked rows
    QString readbackQuality(const Row &r) const;
    QStringList riskyChanges(const QJsonObject &values, int level = tuneplan::High, QStringList *keys = nullptr) const;  // rows of that risk that would change
    /// High-risk Autotune changes need a current ABBA proof or an explicit override. false: do not apply.
    /// `autotune`: the preset's Autotune record (goal, weights), empty for a preset made by hand. Fills
    /// `verifiedFor` with the goal and weights the proof was found for.
    bool confirmAutotuneRisk(const QString &name, const QJsonObject &values, const QJsonObject &autotune, QJsonObject *verifiedFor);
    /// `verifiedFor` not empty: the helper applies only with a verification for that goal and those weights.
    void applyValues(const QJsonObject &values, const QString &preset, const QJsonObject &verifiedFor = {}, bool approvedPreset = false,
                     const QJsonObject &storageInstances = {}, bool trial = false);
    void revertRow(const QString &key);
    /// `unreached` gets the reason when no helper answered (`then` is not called); nothing at all is called while busy_.
    void runOp(const QJsonObject &req, const QString &what, std::function<void(const QJsonObject &)> then = {},
               std::function<void(const QString &)> unreached = {});
    struct Approval { QString name; QJsonObject preset; };
    void approveNext(quint64 session, QList<Approval> left, QStringList errors, std::function<void(const QString &error)> done);
    // Stores the preset's values root-owned (tune-helper preset_save) so it can be applied by name; then() runs on success.
    /// `force`: values this computer refuses are left out of the approved copy instead of refusing the preset.
    void approvePreset(const QString &name, const QJsonObject &preset, std::function<void()> then, bool force = false);
    struct Approving { QString name; QJsonObject preset; std::function<void()> then; } approving_;  ///< the one under way
    QMap<QString, QPushButton *> homeApply_;
    void refreshEditorLock();
    void refreshPresetApplyLock();
    void setBusy(bool b);
    void showStatus(const QString &msg, const char *color = nullptr, int ms = 6000);

    QList<Row> rows_;
    QList<RowSection> sections_;
    QJsonObject topology_, state_, boot_, isolation_, baselineValues_;
    bool readbackStale_ = true;
    QJsonArray discovered_;  // scheduler entries the helper's table does not know (read-only)
    QJsonArray shadows_;     // tune::SHADOWS: {"global", "when", "keys"}
    QJsonArray refines_;     // tune::REFINES: {"global", "keys"}
    /// The available rows that set a part of what `key` sets, one CCD or one device each.
    QStringList narrower(const QString &key) const;
    bool held(const QString &key) const { return state_.value("keys").toArray().contains(key); }
    /// Editor values of the Experimental page that are no values of the setting.
    static inline const QString MIXED = QStringLiteral("mixed"), STOCK = QStringLiteral("@stock");
    /// Held by Centurion while no single value describes what stood there before: it can only be released.
    bool ownStock(const Row &r) const;
    bool active_ = false, busy_ = false, describing_ = false, helperMissing_ = false;
    bool needFull_ = true;                 // next describe must read the slow rows too
    int opGen_ = 0;                        // bumped when a privileged op starts: a describe begun before it is stale
    QHash<QString, QJsonObject> slowKeep_; // slow rows as of the last full describe

    QLabel *banner_ = nullptr, *bannerDetail_ = nullptr, *status_ = nullptr, *bootLabel_ = nullptr;
    QJsonArray reportedConflicts_;
    /// What did not stand after `request`, as text: for a message box and for the approval of several presets.
    QString issueDetails(const QJsonObject &request, const QJsonObject &reply) const;
    tunerefusal::Words words() const;
    /// Classic: 20 seconds to keep the risky values, in a window of their own.
    void offerTrial(const QJsonObject &trial);
    /// Classic: the values of the highest risk, each confirmed by itself. False: one was not.
    bool confirmCritical(const QJsonObject &values, QJsonObject *confirmed);
    QStringList reportedDrift_;
    QString reportedDriftCandidates_, firmware_, swapTiers_;
    QLabel *conflictBanner_ = nullptr;  // hardware policy and swap tier diagnostics (read-only)
    SceneEngine *scenes_ = nullptr;
    QPushButton *defaultsBtn_ = nullptr;
    QPushButton *presetSave_ = nullptr, *presetApply_ = nullptr;
    QPushButton *presetApprovalCheck_ = nullptr;
    QPushButton *presetApprovalList_ = nullptr;
    int otherApprovals_ = 0;
    QPushButton *presetLoad_ = nullptr, *presetDelete_ = nullptr;
    QPushButton *restoreBtn_ = nullptr, *applyBtn_ = nullptr, *gameBtn_ = nullptr, *bootBtn_ = nullptr, *bootClear_ = nullptr;
    QComboBox *presetCombo_ = nullptr, *affinity_ = nullptr, *autoGoal_ = nullptr, *autoMode_ = nullptr;
    QPushButton *autoBtn_ = nullptr, *autoExploreBtn_ = nullptr;
    // The request of the last Fast result: Explore… asks the same question (goal, weights, profile).
    QJsonObject exploreReq_;
    bool autoRunning_ = false, autoCancelled_ = false;
    QString autoWorking_;                ///< the goal of the running search
    QPointer<QProcess> autoProcess_;
    QJsonObject autoOptions_;            ///< autotuneOptions() of the last search, or of the proposal that is explored
    QStringList autoTimeline_;
    QSpinBox *nice_ = nullptr;
    QComboBox *sliceUs_ = nullptr, *gameShare_ = nullptr, *uclampMin_ = nullptr, *uclampMax_ = nullptr, *memoryLow_ = nullptr, *l3Reserve_ = nullptr;
    QCheckBox *zramRecompress_ = nullptr;
    QCheckBox *autogroup_ = nullptr, *preciseTimers_ = nullptr, *uvCpu_ = nullptr, *uvGpu_ = nullptr, *wirelessLock_ = nullptr;
    QLabel *uvInfo_ = nullptr;
    QLabel *gameSceneNote_ = nullptr;  // options of that scene the game launcher cannot apply
    QComboBox *gameScene_ = nullptr;   // scene the first game switches to (tune.json "game_scene")
    QComboBox *autoCtx_ = nullptr;     // power profile autotune decides for (a scene's, or the live one)
    QLabel *calLabel_ = nullptr;       // immediate / boot calibration status
    QAction *calNowAction_ = nullptr;
    QAction *calStopAction_ = nullptr;
    QAction *verifyNowAction_ = nullptr;
    bool calRequest_ = false;
    QTimer *calWatch_ = nullptr;       // follows the calibration started here until it ends
    QString calWatched_;
    QCheckBox *detectLaunchers_ = nullptr;  // tune.json "detect_launchers": Heroic / Bottles game detection
    QCheckBox *fieldAb_ = nullptr;     // tune.json "field_ab": A/B comparison of the game preset in real games
    void fillGameScenes();
    QLineEdit *lutrisPre_ = nullptr, *lutrisPost_ = nullptr, *lutrisPrefix_ = nullptr, *steam_ = nullptr;
    QLabel *topoLabel_ = nullptr;
    QTabWidget *groups_ = nullptr;
    QHash<QString, QWidget *> homeHolders_;
    QHash<QString, QLabel *> homeBootStatus_;
    QHash<QString, QPushButton *> homeBootLoad_;
    QTimer *poll_ = nullptr, *statusTimer_ = nullptr;
    QString loadedPreset_, activePreset_;  // activePreset_: the one the running values came from, as last shown in the list
    /// Autotune record ("autotune", "summary") of what the editor was last filled from; empty for a preset
    /// made by hand. Kept while rows are edited: the draft is still that proposal, and a changed value
    /// invalidates its verification by itself.
    QJsonObject autotuneOrigin_;
    /// The preset file for the draft in the editor, the same whichever button saves it.
    QJsonObject draftPreset(const QJsonObject &values) const;
};
