#pragma once
#include "testingknobdialog.h"
#include "testingmodel.h"
#include "testingexperiment.h"
#include <QElapsedTimer>
#include <QWidget>
#include <chrono>
#include <functional>
#include <memory>

class AcpiEvents;
class HelperStream;
class LimitSampler;
class LimitWatch;
class LineChart;
class NvmeLoad;
class DiagReportView;
class QComboBox;
class QCheckBox;
class QDoubleSpinBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QTabWidget;
class QTimer;

class TestingPage : public QWidget {
    Q_OBJECT
public:
    explicit TestingPage(QWidget *parent = nullptr);
    bool operationActive() const;
Q_SIGNALS:
    /// Health Center HC18: battery loss on the adapter by day.
    void openAdapterHistory();
protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    struct Pane {
        QWidget *widget = nullptr;
        QHBoxLayout *controls = nullptr;
        QLabel *status = nullptr;
        QString guide;
        DiagReportView *view = nullptr;
    };
    enum Index { Pcie, Nvme, Nvidia, Limits, Wmi, Sleep, TabCount };
    enum class Capture { Idle, LinkA, LinkB, LinkRegisters, LinkState, Experiment, NvmeLoad };
    Pane &addTab(Index index, const QString &name, const QString &guide);
    void showReport(Index index, diag::Report report);
    void capture(Capture mode);
    void tick();
    void showReadings();
    void readLink(Capture mode, bool start);
    void snapshotLink(bool power, std::function<void(healthtesting::LinkRun, std::chrono::steady_clock::time_point)> done);
    void startExperiment(const QJsonObject &write, const QString &setting, const QString &valueA, const QString &valueB);
    void cancelSampling();
    void readNvme();
    void readNvidia(bool baseline);
    void showNvidia();
    bool saveSleepTrials();
    void moveSleepMark(qint64 from);
    void markSleep();
    void answerDisplay(const QString &answer);
    void trackNvidia(const QString &name, const QString &old, const QString &saved);
    void startWmi(bool idle);
    void beginWmiWindow();
    void stopWmi(bool complete);
    void showWmi();
    void setUnlocked(bool unlocked);
    void updateControls();
    void openKnobs(const QString &section);
    void readChanges();
    void restoreAll();
    void measureLatency();
    void showJournal();
    void readDrives();
    void startLoad();
    void showLoad();
    void startWatch();
    void readLimitSources(std::function<void(healthtesting::LimitLog::Sources)> done);
    void markLoad();
    void startSleep();
    void endSleep(const QString &error);

    Pane panes_[TabCount];
    QTabWidget *tabs_;
    QCheckBox *enableWrites_;
    QList<QPushButton *> editButtons_;
    QPushButton *restoreAll_, *dismissCrash_;
    QLabel *notice_;
    healthtesting::ChangeLog changes_;
    bool restoring_ = false;
    QPushButton *linkRead_, *linkA_, *linkB_, *latency_, *linkStop_, *journal_, *nvmeRead_, *nvmeLoadStart_, *nvmeLoadStop_, *nvidiaRead_, *nvidiaBaselineButton_, *sleepMark_, *sleepOk_, *sleepProblem_;
    QDoubleSpinBox *linkLatency_[2];
    QComboBox *nvmeDrive_;
    QWidget *nvmeCharts_;
    LineChart *nvmeTemperature_, *nvmeSpeed_;
    NvmeLoad *load_ = nullptr;
    QJsonArray loads_;
    QComboBox *limitsLength_;
    QCheckBox *limitsGpu_;
    QPushButton *limitsStart_, *limitsStop_, *limitsMark_, *wmiIdleButton_, *wmiActionButton_, *wmiStop_;
    QTimer *timer_, *wmiTimer_;
    QComboBox *wmiAction_;
    AcpiEvents *receiver_ = nullptr;
    HelperStream *hotkeys_ = nullptr;
    Capture mode_ = Capture::Idle;
    TestingExperiment *experiment_ = nullptr;
    quint64 samplingGeneration_ = 0;
    bool samplingWorker_ = false, nvmeBusy_ = false, nvidiaBusy_ = false;
    QElapsedTimer clock_, wmiClock_;
    quint64 lockEpoch_ = 0;
    QList<healthtesting::PowerSample> power_;
    QJsonObject linkStart_;
    QString linkStartError_;
    std::chrono::steady_clock::time_point linkStartedAt_;
    LimitWatch *watch_ = nullptr;
    std::shared_ptr<LimitSampler> limitSampler_; // exists while an observation runs
    bool loadMarked_ = false;
    int watchChanges_ = 0;
    QComboBox *sleepCount_;
    QPushButton *sleepStart_, *sleepStop_;
    HelperStream *sleep_ = nullptr;
    QJsonObject sleepRun_;
    healthtesting::LinkRun linkRuns_[2];
    QJsonObject previousNvme_, nvidiaBaseline_, nvidiaNow_, nvidiaRecords_, nvidiaConfig_;
    QJsonArray sleepTrials_, nvidiaErrors_;
    QMap<uint, QStringList> wmiInventory_;
    healthtesting::WmiWindow idleWindow_, currentWindow_;
    QList<healthtesting::WmiWindow> actionWindows_;
    bool capturingIdle_ = false;
};
