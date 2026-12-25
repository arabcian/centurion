#pragma once
// Health → Curve stability → CPU test: runs `centurion-cpustress` as the user (per core after changing
// per-core Curve Optimizer offsets, all cores after an all-core offset or an Intel undervolt), counts the
// machine checks and lockups the Monitor reports meanwhile, and keeps each result with the CPU curve in
// effect (cpustress.h has the logic and the record). On AMD it can hold the Optimizations "CO validation"
// preset for the length of the test, as a game session of tune-helper, so the previous tuning comes back
// afterwards (and tune-helper's stale-session cleanup returns it if Centurion dies first).
#include "cpustress.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QWidget>
#include <functional>
#include <utility>

class QCheckBox;
class QComboBox;
class QLabel;
class QProcess;
class QPushButton;
class QSpinBox;
class QTimer;
class QTreeWidget;

class CpuStressBox : public QWidget {
    Q_OBJECT
public:
    explicit CpuStressBox(QWidget *parent = nullptr);
    ~CpuStressBox() override;
    bool operationActive() const { return proc_ || starting_ || settling_ || presetHeld_ || releasingPreset_; }
    /// The "CO validation" preset is in effect for the test, or is being taken back.
    bool holdsPreset() const { return presetHeld_ || releasingPreset_; }
    /// Takes the preset back now (a scene brings its own); the test goes on. `done` runs once the earlier tuning is back.
    void yieldPreset(std::function<void()> done);
    /// A new kernel event of this session (CurvePage::onFault): machine checks and lockups count against a running test.
    void onFault(const QJsonObject &e);
    /// Whether the kernel log is read live (CurvePage::setKernelLog). When not, events come minutes late and are not counted.
    void setKernelLog(bool live);
    /// The stored results, newest first; without the test tool there is none.
    const QTreeWidget *results() const { return results_; }
    static QString loadName(const QString &load);

Q_SIGNALS:
    void alert(const QString &title, const QString &message);
    void resultsChanged();

private:
    double tempMin_ = 1e9, tempMax_ = -1e9;  // CPU temperature range seen during the running test
    void start();
    void launch();
    void finished(int exitCode, bool crashed);
    void conclude(int exitCode, bool crashed, qint64 seconds);
    void releasePreset();
    QJsonObject record(const QString &verdict) const;
    void tick();
    void fill();
    void fillDurations();
    void loadChanged();
    void setIdle(bool idle);
    void note(const QString &text, const char *color);
    static QString loadTip(const QString &load);
    QString cpuName(int cpu) const;
    QString cpuList(const QList<int> &cpus) const;
    int totalSeconds() const;

    QString program_;
    cpustress::Info info_;
    QComboBox *mode_ = nullptr, *load_ = nullptr, *duration_ = nullptr;
    QSpinBox *cycles_ = nullptr;
    QLabel *cyclesLabel_ = nullptr, *durationLabel_ = nullptr, *status_ = nullptr, *klogNote_ = nullptr;
    QCheckBox *transitions_ = nullptr, *preset_ = nullptr;
    QPushButton *run_ = nullptr;
    QTreeWidget *results_ = nullptr;
    QProcess *proc_ = nullptr;
    QTimer *ticker_ = nullptr;
    QElapsedTimer elapsed_;
    QByteArray partial_;
    cpustress::Run run_state_;
    cpustress::Plan plan_;
    cpustress::Mode runMode_ = cpustress::Mode::PerCore;
    QString load_name_, curve_, profileHash_;
    QJsonObject curveRecord_;  // CurvePage::currentCurve at the start: fingerprint and values of the curve under test
    QHash<int, std::pair<int, int>> coreOf_;  // AMD: logical CPU -> (CCD, core slot), the keys of the Curve Optimizer values
    qint64 id_ = 0;
    int durationKind_ = -1;  // which list duration_ holds: 0 whole run, 1 per core
    int seconds_ = 0, cycles_n_ = 1, faults_ = 0;
    QList<int> faultCpus_;
    bool releasingPreset_ = false;
    bool cancelled_ = false, settling_ = false, kernelLive_ = true, presetHeld_ = false, starting_ = false;
    bool presetApplied_ = false, presetYielded_ = false;
    QList<std::function<void()>> onReleased_;  // waiting for releasePreset()
};
