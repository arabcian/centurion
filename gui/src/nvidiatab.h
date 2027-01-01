#pragma once
namespace onscreen { class PollPause; }
// NVIDIA Curve Optimizer tab — port of nvcurve_gui.py (embedded mode).
// Reads/applies the V/F curve, memory offset and VRAM lock through
// nvcurve-root-helper; live stats via NVML (dlopen, only while visible).
#include <QHash>
#include <QElapsedTimer>
#include <QList>
#include <QJsonObject>
#include <QPointF>
#include <QSet>
#include <QVector>
#include <QWidget>
#include "curvehistory.h"
#include "uvplan.h"
#include <algorithm>
#include <climits>
#include <functional>
#include <optional>

class QComboBox;
class QProcess;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTimer;
class VfCurveWidget;
class QThread;
class NvidiaStatusWorker;
struct NvidiaStatusSample;

class TrialBar;
/// Helper reply of a reset: was the VRAM clock lock verifiably released (or absent)?
bool nvidiaLockReleased(const QJsonObject &reply);

class NvidiaTab : public QWidget {
    Q_OBJECT
    friend struct NvidiaTabTestAccess;  // gui/tests/gpucurve_test.cpp
public:
    explicit NvidiaTab(QWidget *parent = nullptr);
    /// An NVIDIA display-class PCI device exists (the tab is only created then).
    static bool present();
    ~NvidiaTab() override;

    QStringList profileNames() const;
    QString defaultProfileName() const;
    bool busy() const { return busy_; }
    bool trialActive() const;
    /// The last trial apply ended with Keep.
    bool trialKept() const;
    /// Keep was pressed at `ms` (TrialBar::nowMs()) or later, and what was kept is still the last write of this page.
    bool trialKeptSince(qint64 ms) const;
    /// A scene wrote or reset the GPU curve: show it, unless the editor holds unsaved changes.
    void curveWrittenByScene();
    /// Tray quick-apply: apply a saved profile by name (no JSON rewrite).
    /// `done` gets the outcome for a caller that does not see this page (the tray).
    using Told = std::function<void(bool ok, const QString &error)>;
    void applyNamedProfile(const QString &name, Told done = {});
    void resetAll(Told done = {});

Q_SIGNALS:
    void profilesChanged();
    /// Open the GPU core test (Health → Curve stability).
    void gpuTestRequested();

protected:
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;

private:
    void closeStats();
    onscreen::PollPause *pause_ = nullptr;
    void showUsage(const QString &gpu, const QString &memory);
    void showState(const QString &state);
    using Done = std::function<void(bool ok, const QJsonObject &reply)>;
    bool runHelper(const QJsonObject &payload, const QString &okMsg, const QString &failMsg, Done done = {}, bool quiet = false);
    void setBusy(bool b, bool quiet = false);  // quiet: a read nobody pressed; the page is greyed out only if it takes long
    void showBusy();
    void log(const QString &s);

    // model
    struct CurveDraft {
        QHash<int, int> offsets;
        QHash<int, qint64> exact;
        int core, flatFrom, flatMhz, cap, comp, capBeforeFlat;
        bool modified;
        bool operator==(const CurveDraft &) const = default;
    };
    CurveDraft curveDraft() const;
    void rememberCurveEdit();
    void clearCurveHistory();
    void updateCurveHistory();
    void restoreCurveDraft(bool redo);
    QList<CurveDraft> undoCurve_, redoCurve_;
    CurveDraft dragFrom_{};  // the draft when the drag of the whole curve began
    bool restoringCurve_ = false;
    int previousCap_ = 209, previousComp_ = 0;
    QPushButton *undoCurveBtn_ = nullptr, *redoCurveBtn_ = nullptr, *restoreEditsBtn_ = nullptr;
    void recompute();
    // Never below -base: the graph clamps there too, so what Apply sends is what the graph shows.
    /// First point the core offset applies to — LACT's curve shift: its editor works on the
    /// points from 30 % of the curve up (127 points → 38), so idle/low-voltage points keep stock.
    int coreStart() const { return int(base_.size()) * 30 / 100; }
    int coreAt(int i) const { return i >= coreStart() ? coreOffset_ : 0; }
    int offsetOf(int i) const {
        return std::max(pointOffsets_.value(i, 0) + coreAt(i), i < base_.size() ? -int(base_[i].y()) : INT_MIN);
    }
    void setOffsetClamped(int i, int total);
    void updateCoreOffsetUi();
    void onSelectionChanged();
    void resetGraphToLastRead();
    void discardEdits();
    void limitsWritten(std::initializer_list<QLatin1String> keys);
    bool loadCurveFile(const QString &file, const QString &requestId, QJsonArray *out, const QJsonObject &expectedDevice = {}, QJsonObject *result = nullptr);
    void showCurveTransactions();
    void applyMemOffset(const QJsonObject &result);
    void syncMemLock(const QJsonValue &record);
    void showLockKnown(bool known);
    void keepDraft(const QJsonObject &draft);
    void restoreKeptDraft();
    void takeGpuPoints(const QJsonArray &pts, bool keepOffsets);
    void adoptOffsets(const QHash<int, int> &offs);
    void mirrorProfileLimits(const QString &name);
    void selectProfile(const QString &name);

    // actions
    void readCurve(bool quiet = false);
    void readCurveIfUntouched();
    bool gpuAwake() const;
    void applyOffsets();
    QJsonObject draftProfileData() const;
    QJsonValue sentComp() const;
    void validateDraft();
    void vramLock();
    void vramUnlock();
    void saveProfileAs();
    QJsonObject nvcurveConfig() const;
    bool offsetsWithinLimit();
    bool lockComplete();
    void showProfileCap(const QJsonObject &profile);
    void refreshProfiles();
    void onProfileSelected();
    bool applyProfileToUi(const QJsonObject &data, const QString &name);
    QString selectedProfile_;
    void toggleDefault();
    void deleteProfile();
    void pollStats();
    void syncPowerMizer();
    void applyStats(quint64 generation, const NvidiaStatusSample &sample);
    void finishVoltage(quint64 generation, quint64 token, unsigned clock);
    void startSensorStream();
    void stopSensorStream();

    VfCurveWidget *vf_;
    QPushButton *liveButton_ = nullptr;
    // The live view starts by itself once it can; a click that turns it off holds.
    bool liveWanted_ = true, liveRefused_ = false;
    bool liveReady() const;
    QLabel *liveLabel_ = nullptr;
    void updateClock(bool probe = true);
    void readVoltage();
    void probeClock();
    void planUndervolt();
    QVector<uvplan::Evidence> evidence() const;
    void markTestedProfiles();
    quint64 evidenceGeneration_=0;
    bool evidenceJobRunning_=false;
    curvehistory::Sources evidenceSources_;
    QProcess *voltageJob_ = nullptr, *clockJob_ = nullptr;
    int voltageFailures_ = 0;
    // Fixed, root-owned locations as in the helpers; Gentoo installs nvidia-smi in /opt/bin.
    QStringList voltageTools_{QStringLiteral("/usr/bin/nvidia-smi"), QStringLiteral("/bin/nvidia-smi"),
                              QStringLiteral("/opt/bin/nvidia-smi")};
    QString voltageTool() const;
    QLabel *usage_, *state_, *probeResult_;
    QLabel *memoryUse_ = nullptr;  // Experimental: beside the caption of the load
    QPushButton *probeBtn_;
    void stopLive();
    void pauseLive();
    void resumeLive();
    void showCoverageHistory();
    QLabel *temp_, *power_, *clock_, *memClock_, *hotspot_, *vram_, *throttle_;
    QComboBox *powerMizer_ = nullptr;
    QLabel *selLabel_, *voltLabel_, *freqLabel_, *offLabel_;
    QSpinBox *pointSpin_, *flattenSpin_, *coreSpin_, *memSpin_, *lockMinSpin_, *lockMaxSpin_;
    QSpinBox *coreCapSpin_ = nullptr;  // NVML core clock cap (MHz, 0 = none)
    QSpinBox *capCompSpin_ = nullptr;  // added to the cap / flat top when sent (MHz, Blackwell runs below them)
    int capSent() const;               // cap as written to the driver (cap + compensation), 0 = none
    void reportClamping(const QVector<QPointF> &baseBefore, const QHash<int, int> &requested);
    QComboBox *profiles_;
    QPlainTextEdit *log_;
    QList<QPushButton *> actionButtons_;
    QPushButton *readBtn_, *resetBtn_;
    QTimer *statsTimer_;
    QThread *statusThread_ = nullptr;
    NvidiaStatusWorker *statusWorker_ = nullptr;
    quint64 statusGeneration_ = 0, voltageToken_ = 0;
    QElapsedTimer statsBackoff_;
    bool statsPending_ = false, pmRefreshPending_ = false, pmQueryInFlight_ = false;
    bool statusClosing_ = false, statusTimedOut_ = false;
    QElapsedTimer sampleAge_, tempsAge_;
    QProcess *retiringSensorStream_ = nullptr;
    QString gpuUuid_;
    unsigned clockMHz_ = 0;
    double pendingVoltageMv_ = 0;
    QElapsedTimer voltageStarted_;
    class QProcess *sensorStream_ = nullptr;  // root nvcurve-sensors (Blackwell hotspot/partitions)
    bool streamFailed_ = false;
    qint64 streamAt_ = 0;                      // last line received (ms since epoch)

    QVector<QPointF> base_;          // (mV, base MHz) of GPU-domain points
    QHash<int, int> pointOffsets_;   // per-point MHz, on top of coreOffset_
    QHash<int, int> readOffsets_;
    QHash<int,qint64> readExactKhz_, draftExactKhz_;
    QJsonObject evidenceReadback_;
    QJsonObject exactDeltas() const;
    QJsonArray voltageLayout() const;
    QString readSnapshotTime_;
    QVector<int> pointIds_;
    QVector<qint64> pointVoltages_;
    QString readGpuName_;
    QJsonObject readGpuDevice_;
    QJsonObject lastReadDraft_;
    QJsonObject keptDraft_;  // unsaved edits the last Read Curve replaced
    QString pciDevicesDir_ = QStringLiteral("/sys/bus/pci/devices");
    bool curveReadbackValid_ = false;
    bool sceneWrote_ = false;  // a scene changed the curve while another operation ran
    // Root-owned: configuration, profiles and the VRAM lock last set (hal/limits.rs).
    QString configFile_ = QStringLiteral("/etc/nvcurve/config.json"), profilesDir_ = QStringLiteral("/etc/nvcurve/profiles");
    QString runDir_ = QStringLiteral("/run/nvcurve-gui");  // the root helper's result files
    QString memLockFile_ = QStringLiteral("/run/nvcurve-gui/mem_lock_0.json");
    int maxOffset_ = 500;  // MHz per point the helper accepts (max_delta_khz)
    QString coreCapFile_ = QStringLiteral("/run/nvcurve-gui/core_cap_0.json");  // hal/limits.rs: last cap written
    int knownCap_ = 0;               // cap in effect (MHz, incl. compensation; 0 = none) the Core cap box last accounted for
    std::optional<int> recordedCap() const;
    void syncCoreCap();
    bool adoptUnseenCap();
    QVector<int> readFreq_;          // MHz each GPU point actually ran at in the last read
    int coreOffset_ = 0;
    bool curveModified_ = false;
    bool busy_ = false;
    bool firstShow_ = true;
    bool memReadbackKnown_ = false;
    int readMem_ = 0;                // memory offset last reported by NVML
    QSet<int> flattenSel_;           // selection the Flatten box was last filled from
    // Pending flatten (LACT "Flatten right"): sent with Apply / saved with the profile, so the helper
    // resolves it against the live base curve at write time. -1 = none; any edit at/above it drops it.
    int flatFrom_ = -1, flatMhz_ = 0;
    int capBeforeFlat_ = 0;  // the Core cap box before the flatten filled it in
    void showCap(int mhz);
    void startFlatten(int from, int mhz);
    void dropFlatten();
    void touchFlatten(int i) { if (i >= flatFrom_) dropFlatten(); }
    bool flattenPending() const { return flatFrom_ >= 0 && flatFrom_ < base_.size(); }
    TrialBar *trial_ = nullptr;  // "Trial apply": auto-revert unless kept
    void startTrial(const QString &requestId = {});
    QString trialRequestId_;
    void checkTrialResult(quint64 id, int attempt = 0);
    bool managedTrialKept_ = false;
    qint64 keepPressedAt_ = 0;  // TrialBar::nowMs()
    quint64 trialId_ = 0;  // revert responsibility: bumped by every confirmed write
    void clearReleasedLocks(const QJsonObject &reply);
};
