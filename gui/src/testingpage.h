#pragma once
#include "testingknobdialog.h"
#include "testingmodel.h"
#include <QElapsedTimer>
#include <QWidget>
#include <chrono>
#include <memory>

class AcpiEvents;
class LimitSampler;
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
    void hideEvent(QHideEvent *event) override;
private:
    struct Pane {
        QWidget *widget = nullptr;
        QHBoxLayout *controls = nullptr;
        QLabel *status = nullptr;
        QString guide;
        DiagReportView *view = nullptr;
    };
    enum Index { Pcie, Nvme, Nvidia, Limits, Wmi, TabCount };
    enum class Capture { Idle, LinkA, LinkB, Limits, LinkRegisters, LinkState };
    Pane &addTab(Index index, const QString &name, const QString &guide);
    void showReport(Index index, diag::Report report);
    void capture(Capture mode);
    void tick();
    void readLink(Capture mode, bool start);
    void cancelSampling(healthtesting::LimitRun::End end = healthtesting::LimitRun::Interrupted);
    void readLimitSources(bool atEnd);
    void markLoad();
    void readNvme();
    void readNvidia(bool baseline);
    void showNvidia();
    bool saveSleepTrials();
    void markSleep();
    void answerDisplay(const QString &answer);
    void trackNvidia(const QString &name, const QString &old, const QString &saved);
    void startWmi(bool idle);
    void stopWmi(bool complete);
    void showWmi();
    void setUnlocked(bool unlocked);
    void updateControls();
    void openKnobs(const QString &section);

    Pane panes_[TabCount];
    QTabWidget *tabs_;
    QCheckBox *enableWrites_;
    QList<QPushButton *> editButtons_;
    TestingKnobDialog::UndoLog knobUndo_;
    QPushButton *linkRead_, *linkA_, *linkB_, *linkStop_, *nvmeRead_, *nvidiaRead_, *nvidiaBaselineButton_, *sleepMark_, *sleepOk_, *sleepProblem_;
    QDoubleSpinBox *linkLatency_[2];
    QPushButton *limitsStart_, *limitsStop_, *limitsMark_, *wmiIdleButton_, *wmiActionButton_, *wmiStop_;
    QTimer *timer_, *wmiTimer_;
    QComboBox *wmiAction_, *limitsDuration_;
    QCheckBox *limitsGpu_;
    AcpiEvents *receiver_ = nullptr;
    Capture mode_ = Capture::Idle;
    quint64 samplingGeneration_ = 0;
    bool samplingWorker_ = false, nvmeBusy_ = false, nvidiaBusy_ = false;
    QElapsedTimer clock_, wmiClock_;
    quint64 lockEpoch_ = 0;
    QList<healthtesting::PowerSample> power_;
    QJsonObject linkStart_;
    QString linkStartError_;
    std::chrono::steady_clock::time_point linkStartedAt_;
    healthtesting::LimitRun limits_;
    std::shared_ptr<LimitSampler> limitSampler_;  // exists while an observation runs
    int limitSourceReads_ = 0;
    healthtesting::LinkRun linkRuns_[2];
    QJsonObject previousNvme_, nvidiaBaseline_, nvidiaNow_, nvidiaRecords_, nvidiaConfig_;
    QJsonArray sleepTrials_;
    QMap<uint, QStringList> wmiInventory_;
    healthtesting::WmiWindow idleWindow_, currentWindow_;
    QList<healthtesting::WmiWindow> actionWindows_;
    bool capturingIdle_ = false;
};
