#pragma once
#include "testingknobdialog.h"
#include "testingmodel.h"
#include <QElapsedTimer>
#include <QWidget>

class AcpiEvents;
class DiagReportView;
class QComboBox;
class QCheckBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QTabWidget;
class QTimer;

class TestingPage : public QWidget {
    Q_OBJECT
public:
    explicit TestingPage(QWidget *parent = nullptr);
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
    enum class Capture { Idle, LinkA, LinkB, Limits, LinkRegisters };
    Pane &addTab(Index index, const QString &name, const QString &guide);
    void showReport(Index index, diag::Report report);
    void capture(Capture mode);
    void tick();
    void completeLink(Capture mode);
    void cancelSampling();
    void readNvme();
    void readNvidia(bool baseline);
    void startWmi(bool idle);
    void stopWmi(bool complete);
    void showWmi();
    void updateControls();
    void openKnobs(const QString &section);

    Pane panes_[TabCount];
    QTabWidget *tabs_;
    QCheckBox *enableWrites_;
    QList<QPushButton *> editButtons_;
    TestingKnobDialog::UndoLog knobUndo_;
    QPushButton *linkA_, *linkB_, *linkStop_, *nvmeRead_, *nvidiaRead_, *nvidiaBaselineButton_;
    QPushButton *limitsStart_, *limitsStop_, *wmiIdleButton_, *wmiActionButton_, *wmiStop_;
    QTimer *timer_, *wmiTimer_;
    QComboBox *wmiAction_;
    AcpiEvents *receiver_ = nullptr;
    Capture mode_ = Capture::Idle;
    quint64 samplingGeneration_ = 0;
    bool samplingWorker_ = false, nvmeBusy_ = false, nvidiaBusy_ = false;
    QElapsedTimer clock_;
    QList<healthtesting::PowerSample> power_;
    QList<healthtesting::LimitSample> limits_;
    healthtesting::LinkRun linkRuns_[2];
    QJsonObject previousNvme_, nvidiaBaseline_, nvidiaNow_;
    QMap<uint, QStringList> wmiInventory_;
    healthtesting::WmiWindow idleWindow_, currentWindow_;
    QList<healthtesting::WmiWindow> actionWindows_;
    bool capturingIdle_ = false;
};
