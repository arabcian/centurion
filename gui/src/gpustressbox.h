#pragma once
// Health → Curve stability → GPU test: runs `centurion-gpustress` as the user (the VRAM test after a memory
// clock offset change, the core test after a core curve change), counts the kernel GPU errors the Monitor
// reports meanwhile, and keeps each result with the GPU curve state in effect (gpustress.h has the logic and
// the record).
#include "gpustress.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QWidget>

class QComboBox;
class QLabel;
class QProcess;
class QPushButton;
class QSpinBox;
class QTimer;
class QTreeWidget;
class QThread;
class GpuLoadMeter;

class GpuStressBox : public QWidget {
    Q_OBJECT
public:
    explicit GpuStressBox(QWidget *parent = nullptr);
    ~GpuStressBox() override;
    bool operationActive() const { return proc_ || settling_; }
    /// The page is shown (CurvePage::showEvent). `blocked`: an NVIDIA dGPU is on the bus but unusable. Listing the
    /// Vulkan devices would then wake it or hang on it, so the tool is not run and the test is not offered.
    /// `asleep`: usable, but listing would wake it; the page is about more than the GPU, so it waits for a click.
    void refresh(bool blocked, bool asleep = false);
    /// A new kernel event of this session (CurvePage::onFault): errors of the tested GPU's driver count against a running test.
    void onFault(const QJsonObject &e);
    /// Whether the kernel log is read live (CurvePage::setKernelLog). When not, events come minutes late and are not counted.
    void setKernelLog(bool live);
    /// The stored results, newest first; without the test tool there is none.
    const QTreeWidget *results() const { return results_; }
    /// Selects the test of a core curve (the undervolt planner sends the user here). Starts nothing.
    void chooseCore();

Q_SIGNALS:
    void alert(const QString &title, const QString &message);
    void resultsChanged();
    /// "Find GPUs": list them although that wakes a sleeping one.
    void probeRequested();

private:
    void loadDevices();
    void showDevices();
    void start();
    void launch(const gpustress::Plan &p, gpustress::Mode m, int seconds);
    void finished(int exitCode, bool crashed);
    void conclude(int exitCode, bool crashed, qint64 seconds);
    void tick();
    void fill();
    void setIdle(bool idle);
    void note(const QString &text, const char *color);

    QString program_;
    QComboBox *device_ = nullptr, *mode_ = nullptr, *minutes_ = nullptr, *profile_ = nullptr, *vramProfile_ = nullptr;
    QWidget *profileRow_ = nullptr, *vramProfileRow_ = nullptr;
    QSpinBox *percent_ = nullptr;
    QLabel *percentLabel_ = nullptr, *status_ = nullptr, *klogNote_ = nullptr;
    QPushButton *run_ = nullptr;
    QTreeWidget *results_ = nullptr;
    QProcess *proc_ = nullptr, *listProc_ = nullptr;
    QTimer *ticker_ = nullptr;
    QElapsedTimer elapsed_;
    // NVIDIA only: the readings of the tested GPU, taken in a thread of their own while the test runs.
    QThread *meterThread_ = nullptr;
    GpuLoadMeter *meter_ = nullptr;
    gpustress::Load load_;
    bool meterPending_ = false;
    qint64 lastMeterSecond_ = -1, activeSinceMs_ = -1, meterRequestedMs_ = -1;
    quint64 meterGeneration_ = 0;
    std::optional<QByteArray> curveJournal_;
    bool curveChanged_ = false, curveJournalVerified_ = false;
    qint64 id_ = 0;
    QJsonObject record(const QString &verdict, qint64 seconds) const;
    void stopMeter();
    QByteArray partial_;
    gpustress::Run run_state_;
    QList<gpustress::Device> devices_;
    QString pci_, deviceName_, curve_;
    QJsonObject curveRecord_;  // CurvePage::currentCurve at the start
    gpustress::Mode runMode_ = gpustress::Mode::Vram;
    int vendorId_ = 0;  // of the GPU under test
    int seconds_ = 0, faults_ = 0;
    bool cancelled_ = false, blocked_ = false, settling_ = false, kernelLive_ = false, kernelObserved_ = false, crashNote_ = false;
};
