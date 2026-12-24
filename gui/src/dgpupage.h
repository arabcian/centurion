#pragma once
namespace onscreen { class PollPause; }
// Health → dGPU power: everything that decides whether the NVIDIA dGPU can
// reach runtime D3cold, on one page (no commands to remember).
//
// Passive sysfs/procfs diagnostics — runtime-PM attributes, the ACPI power state,
// the driver's own /proc/driver/nvidia report and module parameters, and which
// of the user's processes hold the device open. Nothing here goes through
// NVML/nvidia-smi or PCI config space, so looking at the page never wakes the
// GPU or resets its idle timer. Polled only while the page is visible, on a
// worker thread (a wedged driver must not freeze the GUI).
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QWidget>
#include <memory>

class QCheckBox;
class QPushButton;
class QLabel;
class QTimer;
class QTreeWidget;

class DgpuPage : public QWidget {
    Q_OBJECT
public:
    explicit DgpuPage(QWidget *parent = nullptr);
    static bool present();  // an NVIDIA display-class PCI function exists
    /// Canonical sysfs directory of that function (empty when there is none).
    static QString devicePath();
    /// Processes of the user holding the device at `dev`, as "name (pid) → nodes; …" (empty when none).
    /// Reads /proc only; safe on a worker thread and never wakes the GPU.
    static QString holdersAt(const QString &dev);

    struct Row { QString section, key, value; int level; int pid = 0; quint64 started = 0; };  // 0 plain, 1 good, 2 attention
    struct Report { QString verdict, device; int level = 0; QList<Row> rows, holders; bool pmOff = false; };

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;

private:
    onscreen::PollPause *pause_ = nullptr;
#ifdef CENTURION_HOME_TEST
    friend struct DgpuPageTest;
#endif
    void refresh(bool scanHolders);
    void apply(const Report &r);
    void refreshUsage();          // dgpu_usage from the usage tracker (a helper call, about once a minute)
    void onUsage(const QJsonObject &r);

    void setAwake(bool on);
    void closeProcess();

    QCheckBox *awake_;
    QPushButton *enablePm_, *closeProcess_;
    QLabel *verdict_;
    QTreeWidget *tree_;
    QTimer *timer_;
    struct Session {};
    std::shared_ptr<Session> session_;
    bool busy_ = false, closingProcess_ = false;
    int tick_ = 0;
    QList<Row> holders_;   // last "open handles" scan (rescanned every few ticks)
    bool usageBusy_ = false;
    QList<Row> usageRows_; // "Usage on battery" and "Wake-ups" sections, from the tracker
    Report last_;          // last sysfs report, so the usage rows can be shown without a new scan
    QString shown_;        // text of what the tree shows (skip identical rebuilds)
};
