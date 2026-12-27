#pragma once
namespace onscreen { class PollPause; }
#include <QHash>
// Ryzen Curve Optimizer tab — port of ryzen_curve_optimizer.py.
// Per-slot CO offsets on the fixed 8-slot-per-CCD SMU grid, all-core
// offset, reset, and per-user profiles; writes via ryzen-co-helper.
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QWidget>
#include <functional>
#include <optional>

class QButtonGroup;
class QBoxLayout;
class QCheckBox;
class QGridLayout;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
namespace dials { class Ring; }
namespace livetiles { class Sparkline; }
class QTabWidget;
class QPushButton;
class QFile;
class QScrollArea;

namespace ryzen {
struct PhysCore { QList<int> cpus; std::optional<int> highestPerf; std::optional<int> coreId; };  // coreId: topology/core_id
struct Layout {
    int ccdCount = 0;
    QMap<int, QList<PhysCore>> cores;  // per CCD, ascending logical-CPU order
    QSet<int> parked;                  // CCDs parked by Optimizations (from tune-helper's park record)
    QMap<int, int> l3Kib;              // per CCD: L3 size (KiB) - hardware identity, e.g. the V-Cache die
    QList<int> offline;                // present CPUs that are offline and not part of a parked CCD
    QMap<int, QList<int>> smuSlots;    // per CCD, ascending: the slots the SMU answered for (last live read; empty = none yet)
};
/// What a live read found; detect() returns it from then on (a fuse map does not change).
void rememberSmuSlots(const QMap<int, QList<int>> &slots);
/// CPUs of the CCD parked by Optimizations, if the park is still in effect.
QList<int> parkedCpus();
Layout detect();
/// Empty when each core's list position is its SMU slot (CO Search relies on it); else why it is not.
QString slotMappingProblem(const Layout &layout);
QString profilesDir();
inline constexpr int ExtremeThreshold = -35;
/// The most negative CO offset ryzen-co-helper accepts for a CPU (crates/centurion-helpers/src/smu.rs, `detect` and
/// `SPECS`): -30 on Zen 3/3+ (Cezanne family 0x19 model 80, Rembrandt models 64/68), -50 on every other family.
constexpr int coFloorFor(int family, int model) {
    return family == 0x19 && (model == 80 || model == 64 || model == 68) ? -30 : -50;
}
/// coFloorFor() for this CPU (/proc/cpuinfo, read once).
int coFloor();
/// Whether ryzen-co-helper takes per-core offsets on a CPU (smu.rs, `per_core`): not on Strix Point, Krackan and Strix Halo.
constexpr bool perCoreSupportedFor(int family, int model) {
    return !(family == 0x1A && (model == 32 || model == 36 || model == 96 || model == 112));
}
/// perCoreSupportedFor() for this CPU.
bool perCoreSupported();
bool confirmExtreme(QWidget *parent, int mostNegative);
}

class TrialBar;
class RyzenTab : public QWidget {
    Q_OBJECT
public:
    explicit RyzenTab(QWidget *parent = nullptr);
    ~RyzenTab() override;
    bool operationActive() const { return busy_; }
    bool trialActive() const;
    void refreshAdvanced();

    QStringList savedProfileNames() const;
    /// Load + apply in one step (tray). All-core then per-core, chained.
    bool applyNamedProfile(const QString &name);
    void applyReset();

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    void changeEvent(QEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;

private:
    onscreen::PollPause *pause_ = nullptr;
    void updateCurveMonitor();
    /// The live readings are on screen. Experimental: they stand over every page, not only the curve's.
    bool monitorShown() const;
    QWidget *readings_ = nullptr;      // Experimental: the strip that holds them
    void ensureCores();
    void fitCoreScroll();
    /// Experimental: CCD0 | all cores | CCD1 where they fit, else the middle above them, else all in one column.
    void placeCores();
    /// Experimental: gives the slot rows their share of the window's height (curvefit.h).
    void fitCurvePage();
    void queueFit();
    bool eventFilter(QObject *o, QEvent *e) override;
    int slotsOpened_ = 0, fieldWide_ = 0;  // what the slot rows of one CCD have above curvefit::BASE
    bool fitQueued_ = false, fitting_ = false;
    QWidget *logBox_ = nullptr;
    QWidget *curveControls_;
    QWidget *curvePage_ = nullptr;     // Experimental: the scrolled page over its action bar
    QBoxLayout *centre_ = nullptr;     // Experimental: the dial beside or over its keys
    QWidget *centreBox_ = nullptr;
    int coreShape_ = -1;
    QScrollArea *coreScroll_ = nullptr;
    QWidget *coreGrid_ = nullptr;
    struct Slot {
        int ccd, slot;
        QLineEdit *entry;
        QCheckBox *disable;
        QWidget *row;
        QLabel *cppc;
        QLabel *mhz, *volt, *watt;  // live monitor
    };
    void updateParked();
    void refreshCppc();
    QString ccdName(int ccd) const;
    enum class Parse { Disabled, Empty, Ok, Invalid, Range };
    std::pair<Parse, int> parse(const Slot &s) const;
    QList<Slot *> activeSlots();

    void setCoreMode(bool allCcds);
    void fillCcd(int ccd);
    void clearCores();
    bool applyAllCore(std::function<void()> then = {}, bool preview = false);
    bool applyPerCore(std::function<void()> then = {}, bool preview = false);
    bool runOp(const QString &op, const QJsonObject &params, std::function<void()> then = {}, bool preview = false);
    void setBusy(bool b);
    void refreshWriteButtons();
    void updateCoreNote();
    void refreshRecordButton();
    /// `fieldsMatch`: the fields that count still show the active curve.
    void curveChanged(bool fieldsMatch);
    void log(const QString &msg, const QString &level = "info");
    void requestLiveOffsets();
    void refreshLiveOffsets();
    /// The fields still show the last live read: no CO write (co-state.json) and no suspend since.
    bool liveOffsetsCurrent() const;
    void trackOffsetEdits(QLineEdit *entry);

    void reloadProfiles();
    /// Selects the saved profile the processor runs with, or none.
    void showActiveProfile(const QMap<QPair<int, int>, int> &live);
    void updateVerified();
    QJsonObject namedProfile(const QString &op);
    static QString profileOp(const QJsonObject &state);
    void saveProfile();
    bool loadProfile();
    void deleteProfile();
    QJsonObject currentState();

    ryzen::Layout layout_;
    int ccdCount_ = 2;
    QList<Slot> slots_;
    QSet<int> activeCcds_;
    QMap<int, QWidget *> ccdColumns_;
    QGridLayout *coreCards_ = nullptr;
    bool coresBuilt_ = false;
    QList<QWidget *> slotAnchors_;  // search targets of the slots until the cards exist
    std::function<void(bool unlocked)> refreshLock_;
    QMap<int, QLineEdit *> fillEntries_;
    QList<QPushButton *> applyButtons_;
    QLineEdit *coall_ = nullptr;
    QPushButton *liveCoRefresh_ = nullptr;
    QSet<QLineEdit *> liveCoFields_;
    quint64 coFieldRevision_ = 0;
    bool fillingFields_ = false;                       // a live read is writing the fields
    bool coallEdited_ = false, slotsEdited_ = false;   // typed since the last live read, load or apply
    QLabel *liveNote_ = nullptr, *coreNote_ = nullptr, *mapNote_ = nullptr;
    QPushButton *perCoreApply_ = nullptr;
    bool liveReadPending_ = false, liveReadInFlight_ = false;
    QString liveReadToken_;       // co-state.json identity at the last successful live read
    qint64 liveReadSuspend_ = -1;  // suspend offset at that read
    QMap<int, QLabel *> ccdTitles_;
    QSet<int> parkedNow_;
    QString x3dMode_;
    QString cppcPrevMode_;                                      // mode at the previous refresh
    QMap<int, QList<std::optional<int>>> cppcPrevLive_;         // per CCD: live ranks at the previous refresh

    // Live monitor (no CoreFreq module): MHz / temperatures / boost from sysfs+procfs every
    // tick; VID volts and RAPL watts from ryzen-co-helper's monitor_stream (root, MSRs).
    void monitorTick();
    void startMsrStream();
    void stopMsrStream();
    void showMsr(const QJsonObject &s);
    class QTimer *monTimer_ = nullptr;
    void toggleRecording();
    void stopRecording();
    void recordSample(const QJsonObject &sample);
    QPushButton *recordButton_ = nullptr;
    QFile *recording_ = nullptr;
    bool recordingJson_ = false;
    quint64 recordingSample_ = 0;
    QCheckBox *msrOn_ = nullptr;
    QLabel *tctl_ = nullptr, *boost_ = nullptr, *peakClock_ = nullptr, *packagePower_ = nullptr;
    QLabel *monitorDetails_ = nullptr;
    QMap<QString, QLabel *> limitReadings_;
    QHash<QLabel *, livetiles::Sparkline *> traces_;      // Experimental: the last minutes beside each reading
    QMap<QString, dials::Ring *> limitRings_;  // Experimental: how much of each limit is in use
    double peakMhz_ = 0, peakWatts_ = 0;       // highest core readings since the page was opened
    QMap<int, QLabel *> ccdTemps_, ccdPowers_;
    class QProcess *msrStream_ = nullptr;  // parented to qApp (root child: exits on stdin EOF)
    bool msrGotSample_ = false;
    int streamMs_ = 1000;  // the interval the running stream was started with
    QHash<QString, double> limitSecs_;  // seconds each PM-table limit was binding since the monitor started
    QJsonObject msr_;                      // latest helper sample
    class QRadioButton *rAll_ = nullptr;
    QComboBox *profileCombo_ = nullptr;
    QLabel *verified_ = nullptr;  // CPU test result of the selected profile (cpustress.h)
    QString loadedName_;          // profile last loaded or saved, and the grid state it gave (namedProfile)
    QJsonObject loadedState_;
    QString loadedOp_;            // the write that profile applies: set_coall or set_coper_batch
    QPlainTextEdit *log_ = nullptr;
    class RyzenAdvanced *advanced_ = nullptr;
    bool busy_ = false, profilesReady_ = true;
    TrialBar *trial_ = nullptr;
    void offerTrial(const QString &id, qint64 deadline);
    void trialControl(const QString &op, const QString &id, qint64 deadline);
    void reportRollback(const QJsonObject &result);
};
