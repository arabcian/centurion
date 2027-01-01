#pragma once
namespace onscreen { class PollPause; }
#include <optional>
// Intel Undervolt tab — OC mailbox voltage offsets (5 planes), IccMax,
// TCC offset and package power limits, via intel-uv-helper (pkexec).
// Created only when the CPU vendor is GenuineIntel (see MainWindow).
#include <QJsonArray>
#include <QHash>
#include <QJsonObject>
#include <QWidget>
#include <functional>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGridLayout;
class QGroupBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTimer;

namespace inteluv {
QString profilesDir();  // ~/.config/centurion/intel-uv-profiles
}

class TrialBar;
class IntelTab : public QWidget {
    Q_OBJECT
public:
    explicit IntelTab(QWidget *parent = nullptr);
    ~IntelTab() override;
    bool operationActive() const { return busy_; }

    QStringList savedProfileNames() const;
    void applyReset();
    QString resetScope() const;  // what Reset voltages puts back, in words
    bool trialActive() const;
    /// A quit signal: ends a running trial. True once nothing is left to undo.
    bool prepareForShutdown();

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;

private:
    onscreen::PollPause *pause_ = nullptr;
    friend struct IntelTabTestAccess;  // gui/tests/inteltrial_test.cpp
    void showTransitions();
    void showStock();
    // Voltage planes only: `present` = offered on this CPU, `answered` = has been read since the start.
    struct Row { QString key; QCheckBox *on; QDoubleSpinBox *val; QLabel *cur; bool present = true, answered = false; };
    static void setPresent(Row &r, bool present);
    struct PlRow { QCheckBox *on; QDoubleSpinBox *w, *s; QLabel *cur; };

    QJsonObject currentProfile() const;
    void setProfile(const QJsonObject &p);
    bool validate(const QJsonObject &p, bool boot = false);
    bool hardwareRead();  // false (and says so) until the CPU has been read once
    void applySelected();
    void readStatus(bool quiet = false);
    void showStatus(const QJsonObject &s);
    QGroupBox *buildProfileBox();
    QGroupBox *buildGlobalBox();
    QLayout *buildMonitorRow();
    QGroupBox *buildVoltageBox();
    QGroupBox *buildExtrasBox();
    QGroupBox *buildReasonsBox();
    void logToCsv(bool on);
    QGroupBox *buildLimitsBox();
    void addCurrentAndTurboRows(QGridLayout *lg, int &r);
    void addPowerRows(QGridLayout *lg, int &r);
    void addFrequencyRows(QGridLayout *lg, int &r);
    QGroupBox *buildDaemonBox();
    QGroupBox *buildActionsBox();
    QGroupBox *buildLogBox();
    void renderVoltages(const QJsonObject &s);
    void renderIccMax(const QJsonObject &s);
    void renderTemperature(const QJsonObject &s);
    void renderTurbo(const QJsonObject &s);
    void renderFrequency(const QJsonObject &s);
    void renderPower(const QJsonObject &s);
    void renderPlatform(const QJsonObject &s);
    void renderStatus();  // status_ on the controls: ranges, live values, and no tick for what this CPU refuses
    void domainOverview();
    QJsonObject voltageSnapshot_;
    QJsonObject status_;  // the last Read current, for showStock
    QString voltageSnapshotTime_;
    std::optional<bool> uvLock_;  // result of the last probe_uv_lock (session only)
    bool hardwareUnknown_ = false;  // a rollback or a probe could not put a value back; until a reset works
    static QString unknownText();
    void runOp(const QJsonObject &req, std::function<void(const QJsonObject &)> then = {}, bool quiet = false);
    void setBusy(bool b, bool quiet = false);  // quiet: a read nobody pressed; the keys are greyed out only if it takes long
    void showBusy();
    void setPositive(bool on);
    void importThrottleStop();
    void importThrottleStopFile(const QString &path, int idx);
    void saveBoot();
    static bool readBootConfig(const QString &path, QJsonObject &cfg, QString &error);
    void pollMonitor();          // legacy: one pkexec per sample (old helper without monitor_stream)
    void startMonitor();
    void stopMonitor();
    void startMonitorStream();   // one pkexec per session, one JSON line per sample
    void stopMonitorStream();
    void showMonitor(const QJsonObject &s);
    void updateLimits(const QJsonObject &limits);
    void resetLimits();
    QJsonArray hwpRules() const;
    void log(const QString &msg, const QString &level = "info");

    void reloadProfiles();
    void saveProfile();
    bool loadProfile(const QString &name);
    void deleteProfile();

    QList<Row> volt_, icc_;
    QCheckBox *link_ = nullptr, *tjOn_ = nullptr, *mchbar_ = nullptr;
    QLabel *noPlanes_ = nullptr;      // shown while no voltage plane has answered
    QList<QWidget *> planeInfo_;       // column heads and the undervolt note: hidden with the planes
    QSpinBox *tj_ = nullptr;
    QCheckBox *turboOn_ = nullptr;
    QSpinBox *turbo_ = nullptr;
    QLabel *turboCur_ = nullptr;
    QLabel *tjCur_ = nullptr, *info_ = nullptr, *bootLbl_ = nullptr, *plLock_ = nullptr, *effCur_ = nullptr;
    PlRow pl1_{}, pl2_{};
    QComboBox *profileCombo_ = nullptr;
    QPlainTextEdit *log_ = nullptr;
    QList<QPushButton *> buttons_;
    // extras (undervolt.py --force/--lock, throttled BDPROCHOT/cTDP)
    QCheckBox *positive_ = nullptr, *lock_ = nullptr;
    QComboBox *bdprochot_ = nullptr, *ctdp_ = nullptr;
    // ThrottleStop TPL/FIVR counterparts: clamp (tristate: partial = untouched), PL4/PP0 (powercap),
    // MMIO disable, turbo groups, intel_pstate perf %/EPP, uncore range, C1E, package C-state limit
    QCheckBox *clamp1_ = nullptr, *clamp2_ = nullptr, *pl4On_ = nullptr, *pp0On_ = nullptr, *mmioOff_ = nullptr;
    QDoubleSpinBox *pl4_ = nullptr, *pp0_ = nullptr;
    QLabel *pl4Cur_ = nullptr, *pp0Cur_ = nullptr;
    QCheckBox *groupsOn_ = nullptr;
    QList<QSpinBox *> groups_;
    int groupCount_ = 0, hwGroups_ = 0;  // groups in the table being edited / on this CPU (0 = not read)
    void showGroups(int n);
    QLabel *groupsCur_ = nullptr;
    QCheckBox *perfOn_ = nullptr, *uncOn_ = nullptr, *cstOn_ = nullptr;
    QSpinBox *perfMin_ = nullptr, *perfMax_ = nullptr, *uncMin_ = nullptr, *uncMax_ = nullptr, *cst_ = nullptr;
    QComboBox *epp_ = nullptr, *c1e_ = nullptr;
    QLabel *perfCur_ = nullptr, *uncCur_ = nullptr, *cstCur_ = nullptr;
    // boot / daemon (throttled AC/BATTERY + Update_Rate_s, intel-undervolt daemon/hwphint)
    QComboBox *bootTarget_ = nullptr;
    QSpinBox *interval_ = nullptr;
    QJsonArray hwpLoaded_;  // the loaded profile's rules: only the first one's first condition is editable
    QCheckBox *reapply_ = nullptr, *hwpOn_ = nullptr, *hwpMulti_ = nullptr;
    QComboBox *hwpMode_ = nullptr, *hwpAlgo_ = nullptr, *hwpLoadHint_ = nullptr, *hwpNormalHint_ = nullptr, *hwpDomain_ = nullptr, *hwpCmp_ = nullptr;
    QDoubleSpinBox *hwpThreshold_ = nullptr, *hwpWatts_ = nullptr;
    // daemon temperature alarm (ThrottleStop failsafe alarm): lower PL1/PL2 at a package temperature
    QCheckBox *alarmOn_ = nullptr;
    QSpinBox *alarmTemp_ = nullptr;
    QDoubleSpinBox *alarmPl1_ = nullptr, *alarmPl2_ = nullptr;
    // live monitor (throttled --monitor)
    QCheckBox *monOn_ = nullptr;
    QLabel *monLbl_ = nullptr;
    QTimer *monTimer_ = nullptr;
    QJsonObject monPrev_;
    // perf-limit-reason counters (MSR 0x64F / 0x6B0 / 0x6B1)
    QHash<QString, QLabel *> limCells_;   // "core:10" → cell
    QHash<QString, int> limCounts_;       // samples in which the reason was active
    QLabel *limInfo_ = nullptr;
    // per-CPU table (ThrottleStop main window): MHz, C0 %, °C, max °C since "Clear max"
    class QTableWidget *cpuTable_ = nullptr;
    QHash<int, int> maxTemp_;
    void updateCpuTable(const QJsonObject &s);
    // live-monitor history: trend chart (last 5 min) and an optional CSV log (ThrottleStop Log File)
    class LineChart *trend_ = nullptr;
    QComboBox *trendSel_ = nullptr;
    QCheckBox *csvOn_ = nullptr;
    class QFile *csv_ = nullptr;
    struct Sample { double t, pkgW, coreW, pkgC, vcore; };
    QVector<Sample> hist_;
    void recordSample(const QJsonObject &s, double pkgW, double coreW);
    void drawTrend();
    QPushButton *limRun_ = nullptr;
    int limSamples_ = 0;
    qint64 limMs_ = 0;  // time those samples stand for
    bool clearLogsNext_ = false;
    bool busy_ = false, monInFlight_ = false;
    class QProcess *monStream_ = nullptr;  // parented to qApp (root child: exits on stdin EOF)
    bool monStreamFailed_ = false;         // helper predates monitor_stream → per-sample polling
    bool monStreamGotSample_ = false;
    int streamMs_ = 2000;  // the interval the running stream was started with
    TrialBar *trial_ = nullptr;
    bool exitRevertAsked_ = false;
    void revertTrial(quint64 id);  // "Trial apply": auto-revert unless kept
    quint64 trialId_ = 0;  // revert responsibility: bumped by every confirmed write
    bool trialRevert_ = false;  // the next runOp is a trial's revert
};
