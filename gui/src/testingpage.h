#pragma once
#include "charts.h"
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
class NvmeLoad;
class DiagReportView;
class QComboBox;
class QCheckBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QTabWidget;
class QTimer;
class QVBoxLayout;
class TestingPresets;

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
        QWidget *bar = nullptr;  // Experimental: the frame around the controls
        QLabel *status = nullptr;
        QString guide;
        DiagReportView *view = nullptr;
    };
    /// The first four are the tabs of the PCIe page. Experimental shows PcieState on three tabs, one table on each.
    enum Index { PcieState, PcieCompare, PcieLatency, PcieJournal, Nvme, Limits, Wmi, Sleep, PciePower, PciePorts, TabCount };
    enum class Capture { Idle, LinkA, LinkB, LinkRegisters, LinkState, Experiment, NvmeLoad };
    Pane &addTab(Index index, const QString &name, const QString &guide, QTabWidget *tabs = nullptr);
    void showReport(Index index, diag::Report report);
    void showPcieState(const healthtesting::LinkRun &run);
    void setStatus(Index index, const QString &text);  ///< the tabs of one PCIe reading say the same
    void capture(Capture mode);
    void tick();
    void showReadings();
    void readLink(Capture mode, bool start);
    void snapshotLink(bool power, std::function<void(healthtesting::LinkRun, std::chrono::steady_clock::time_point)> done);
    void startExperiment(const QJsonObject &write, const QString &setting, const QString &valueA, const QString &valueB);
    void cancelSampling();
    void arrangeBars();  ///< Experimental: what each tab is for in the middle of its bar
    void balance(Index index);  ///< Experimental: charts take the page while there is no report
    QWidget *addCharts(Pane &pane, const QList<QPair<LineChart **, QLabel *>> &charts);
    void showNvmeCharts(const QVector<LineChart::Point> &temperature, const QVector<LineChart::Point> &speed, const QString &speedName, double limit);
    void splitNvme();
    void splitLimits();
    QVBoxLayout *addPart(QTabWidget *tabs, const QString &name, const QString &guide);
    void readNvme();
    void showNvme();
    void startNvmeWatch(bool besideLoad);
    void sampleNvme();
    void endNvmeWatch();
    void startWmi(bool idle);
    void beginWmiWindow();
    void readWmiState(std::function<void()> opened);
    void stopWmi(bool complete);
    void showWmi();
    void setUnlocked(bool unlocked);
    void updateControls();
    void openKnobs(const QString &section);
    void readChanges();
    void restoreAll();
    void showWorkloads();
    void enterWorkload(int index);
    void measureLatency();
    void showJournal();
    void readDrives();
    void startLoad();
    void showLoad();
    void startWatch();
    void showPower();
    void saveRecipe();
    void repeatRecipe();
    void readLimitSources(std::function<void(healthtesting::LimitLog::Sources)> done);
    void startSleep();
    void endSleep(const QString &error);

    Pane panes_[TabCount];
    QTabWidget *tabs_, *pcieTabs_, *nvmeTabs_ = nullptr, *limitsTabs_ = nullptr;
    QList<DiagReportView *> limitsViews_;  // Experimental: the tabs beside Summary
    DiagReportView *nvmeRunsView_ = nullptr;
    TestingPresets *presets_;
    QCheckBox *enableWrites_;
    QList<QPushButton *> editButtons_;
    QPushButton *restoreAll_, *dismissCrash_;
    QLabel *notice_;
    healthtesting::ChangeLog changes_;
    bool restoring_ = false;
    QList<QPushButton *> linkReads_;
    QPushButton *linkA_, *linkB_, *latency_, *linkStop_, *nvmeRead_, *nvmePin_, *nvmeWatchButton_, *nvmeLoadStart_, *nvmeLoadStop_;
    QPushButton *linkLatency_[2];
    QComboBox *nvmeDrive_;
    QWidget *nvmeCharts_;
    LineChart *nvmeTemperature_, *nvmeSpeed_;
    QLabel *nvmeTemperatureName_, *nvmeSpeedName_;
    diag::Report nvmeReport_; // the last SMART reading or load test; the watched temperatures are added to it
    std::optional<healthtesting::NvmeRun> nvmeWatch_; // the running one
    QTimer *nvmeWatchTimer_;
    quint64 nvmeWatchGeneration_ = 0;
    bool nvmeWatchBesideLoad_ = false, nvmeSampling_ = false;
    QList<healthtesting::NvmeRun> nvmeRuns_;
    healthtesting::NvmeRun nvmeLastWatch_;
    NvmeLoad *load_ = nullptr;
    QJsonArray loads_;
    QComboBox *limitsLength_, *limitsLoad_;
    QCheckBox *limitsGpu_;
    QWidget *limitsCharts_;
    LineChart *limitsCpu_, *limitsGpuPower_;
    QLabel *limitsGpuName_;
    QJsonObject limitsSetup_, limitsRecipe_; // the last observation's setup and the saved one
    QPushButton *limitsStart_, *limitsStop_, *limitsSave_, *limitsRepeat_, *limitsHistory_, *wmiIdleButton_, *wmiActionButton_, *wmiStop_;
    QTimer *timer_, *wmiTimer_;
    QComboBox *wmiAction_;
    AcpiEvents *receiver_ = nullptr;
    HelperStream *hotkeys_ = nullptr;
    Capture mode_ = Capture::Idle;
    Index measuring_ = PcieState; // the pane whose reading runs or ran last
    TestingExperiment *experiment_ = nullptr;
    quint64 samplingGeneration_ = 0;
    bool samplingWorker_ = false, nvmeBusy_ = false;
    QElapsedTimer clock_, wmiClock_;
    quint64 lockEpoch_ = 0;
    QList<healthtesting::PowerSample> power_;
    QJsonObject linkStart_;
    QString linkStartError_;
    std::chrono::steady_clock::time_point linkStartedAt_;
    LimitWatch *watch_ = nullptr;
    std::shared_ptr<LimitSampler> limitSampler_; // exists while an observation runs
    int watchChanges_ = 0;
    quint64 watchRun_ = 0; // the last observation started
    QComboBox *sleepCount_;
    QPushButton *sleepStart_, *sleepStop_;
    HelperStream *sleep_ = nullptr;
    QJsonObject sleepRun_;
    healthtesting::LinkRun linkRuns_[2];
    QDateTime nvmeReferenceAt_, nvmeReadAt_;
    QJsonObject nvmeReference_, nvmeNow_;
    QMap<uint, QStringList> wmiInventory_;
    healthtesting::WmiWindow idleWindow_, currentWindow_;
    QList<healthtesting::WmiWindow> actionWindows_;
    bool capturingIdle_ = false, wmiReading_ = false;
    quint64 wmiGeneration_ = 0;
};
