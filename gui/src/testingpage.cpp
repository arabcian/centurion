#include "testingpage.h"
#include "testingknobdialog.h"
#include "unlock.h"

#include "acpievents.h"
#include "charts.h"
#include "diagreportview.h"
#include "diagsources.h"
#include "helperstream.h"
#include "limitwatch.h"
#include "testingsampler.h"
#include "nvmeload.h"
#include "privileged.h"
#include "systemdiagnostics.h"
#include "userhelper.h"

#include <QApplication>
#include <QCheckBox>
#include <QMessageBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QHideEvent>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QTabWidget>
#include <QThreadPool>
#include <QTimer>
#include <QVBoxLayout>
#include <chrono>
#include <utility>

namespace {
// A capture ends with enough new battery readings: they come every second on some machines, every few seconds on others.
constexpr int SampleIntervalMs = 500;
constexpr int CaptureMinMs = 12000, CaptureMaxMs = 45000;
constexpr int WmiWindowMs = 5000;

template <typename Work, typename Complete>
void readInBackground(QObject *owner, Work work, Complete complete) {
    QPointer<QObject> guard(owner);
    QThreadPool::globalInstance()->start([guard, work = std::move(work), complete = std::move(complete)] {
        auto value = work();
        QMetaObject::invokeMethod(qApp, [guard, value = std::move(value), complete] () mutable {
            if (guard) complete(std::move(value));
        }, Qt::QueuedConnection);
    });
}

QSettings testingSettings() {
    return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
}

QJsonObject savedObject(const char *key) {
    const QByteArray saved = testingSettings().value(QLatin1String(key)).toByteArray();
    return saved.size() <= 65536 ? QJsonDocument::fromJson(saved).object() : QJsonObject{};
}

bool saveObject(const char *key, const QJsonObject &value) {
    auto settings = testingSettings();
    settings.setValue(QLatin1String(key), QJsonDocument(value).toJson(QJsonDocument::Compact));
    settings.sync();
    return settings.status() == QSettings::NoError;
}
constexpr char NvidiaBaseline[] = "healthTesting/nvidiaBaseline", NvidiaChanges[] = "healthTesting/nvidiaChanges",
               NvidiaSleep[] = "healthTesting/nvidiaSleep", NvidiaErrors[] = "healthTesting/nvidiaErrors";
constexpr int MaxSleepTrials = 20;

QLabel *note(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setProperty("role", "muted");
    return label;
}
}

TestingPage::TestingPage(QWidget *parent) : QWidget(parent), tabs_(new QTabWidget(this)),
    timer_(new QTimer(this)), wmiTimer_(new QTimer(this)) {
    setObjectName(QStringLiteral("healthTesting"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 8);
    auto *heading = new QLabel(tr("Experimental"), this);
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    layout->addWidget(heading);
    layout->addWidget(note(tr("Experiments start in read-only mode. Features move to their permanent sections once repeatable tests show a benefit."), this));
    enableWrites_ = new QCheckBox(tr("Unlock experimental settings"), this);
    restoreAll_ = new QPushButton(tr("Restore all original values"), this);
    auto *writes = new QHBoxLayout;
    writes->addWidget(enableWrites_);
    writes->addStretch(1);
    writes->addWidget(restoreAll_);
    layout->addLayout(writes);
    notice_ = note({}, this);
    dismissCrash_ = new QPushButton(tr("Dismiss"), this);
    auto *notices = new QHBoxLayout;
    notices->addWidget(notice_, 1);
    notices->addWidget(dismissCrash_);
    layout->addLayout(notices);
    notice_->hide();
    dismissCrash_->hide();
    connect(restoreAll_, &QPushButton::clicked, this, &TestingPage::restoreAll);
    connect(dismissCrash_, &QPushButton::clicked, this, [this] {
        testingSettings().setValue(QStringLiteral("healthTesting/dismissedCrash"), changes_.crashedBoot);
        notice_->hide();
        dismissCrash_->hide();
    });
    connect(enableWrites_, &QCheckBox::toggled, this, [this](bool on) {
        if (on && QMessageBox::warning(this, tr("Experimental Settings"),
            tr("These settings are still being evaluated. Live PCIe, NVMe, PMF and firmware changes can interrupt devices or make the system unstable. NVIDIA overrides can affect the next driver load. Save your work first. PCIe and NVMe changes return to the previous value after 15 seconds unless you keep them. Unlock the editors for this visit to Testing?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            enableWrites_->setChecked(false);
        }
        if (!on && experiment_) cancelSampling();
        updateControls();
    });
    layout->addWidget(tabs_, 1);
    tabs_->setDocumentMode(true);

    const auto addButton = [this](Pane &pane, const QString &label, auto action) {
        auto *b = new QPushButton(label, pane.widget);
        pane.controls->insertWidget(pane.controls->count() - 1, b);
        connect(b, &QPushButton::clicked, this, action);
        return b;
    };
    auto &pcie = addTab(Pcie, tr("PCIe"),
        tr("Capture A and B on battery with the same profile and workload. Change one PCIe setting between captures. For ASPM or Runtime PM, keep the generation fixed. Repeat in reverse order. Run A/B in Edit settings does the whole sequence for one setting."));
    linkRead_ = addButton(pcie, tr("Read PCIe state"), [this] { readLink(Capture::LinkState, false); });
    linkA_ = addButton(pcie, tr("Capture A"), [this] { capture(Capture::LinkA); });
    linkB_ = addButton(pcie, tr("Capture B"), [this] { capture(Capture::LinkB); });
    latency_ = addButton(pcie, tr("Measure drive latency"), [this] { measureLatency(); });
    latency_->setToolTip(tr("Time small reads after short and long pauses on every NVMe drive. Takes up to 30 seconds and writes nothing."));
    linkStop_ = addButton(pcie, tr("Stop"), [this] { cancelSampling(); });
    linkA_->setToolTip(tr("Read the battery until it has reported enough new values, 12 to 45 seconds, and read PCIe settings and AER counters at both ends."));
    linkB_->setToolTip(linkA_->toolTip());
    auto *latencyForm = new QFormLayout;
    auto *latencies = new QHBoxLayout;
    for (int i = 0; i < 2; ++i) {
        linkLatency_[i] = new QPushButton(pcie.widget);
        linkLatency_[i]->setToolTip(tr("Optional. After each capture, enter the latencies another program measured during it: one number per line, pasted or from a file."));
        latencies->addWidget(linkLatency_[i]);
        connect(linkLatency_[i], &QPushButton::clicked, this, [this, i] { enterWorkload(i); });
    }
    showWorkloads();
    latencies->addStretch(1);
    latencyForm->addRow(tr("Workload latency"), latencies);
    qobject_cast<QVBoxLayout *>(pcie.widget->layout())->insertLayout(1, latencyForm);

    auto &nvme = addTab(Nvme, tr("NVMe Thermal"),
        tr("Read once at idle and again after the same storage workload. Compare thermal headroom and new throttling transitions. If you adjust HCTM, repeat the workload with the new thresholds. The load test runs the same reads every time and shows temperature and speed as it goes."));
    nvmeDrive_ = new QComboBox(nvme.widget);
    nvmeDrive_->setAccessibleName(tr("Drive to load"));
    nvme.controls->insertWidget(0, nvmeDrive_);
    nvmeLoadStart_ = addButton(nvme, tr("Start load test"), [this] { startLoad(); });
    nvmeLoadStart_->setToolTip(tr("Read from the drive for three minutes and record its temperature, speed and throttling. It writes nothing and stops at the drive's warning temperature."));
    nvmeLoadStop_ = addButton(nvme, tr("Stop"), [this] { cancelSampling(); });
    nvmeRead_ = addButton(nvme, tr("Read controllers"), [this] { readNvme(); });
    nvmeCharts_ = new QWidget(nvme.widget);
    auto *charts = new QGridLayout(nvmeCharts_);
    charts->setContentsMargins(0, 0, 0, 0);
    charts->setHorizontalSpacing(16);
    int column = 0;
    for (auto [chart, name] : {std::pair{&nvmeTemperature_, tr("Temperature")}, std::pair{&nvmeSpeed_, tr("Read speed")}}) {
        *chart = new LineChart(nvmeCharts_);
        (*chart)->setAccessibleName(name);
        (*chart)->setFixedHeight(130);
        charts->addWidget(new QLabel(name, nvmeCharts_), 0, column);
        charts->addWidget(*chart, 1, column);
        charts->setColumnStretch(column++, 1);
    }
    nvmeCharts_->hide();
    auto *nvmeLayout = qobject_cast<QVBoxLayout *>(nvme.widget->layout());
    nvmeLayout->insertWidget(nvmeLayout->indexOf(nvme.view), nvmeCharts_);

    auto &nvidia = addTab(Nvidia, tr("NVIDIA Options"),
        tr("Save a baseline before a driver update. A change saved in the editor here is tracked until the next baseline. Read again after boot, change one variable per experiment, and compare the relevant resume behavior, profiling access, or kernel events."));
    nvidiaRead_ = addButton(nvidia, tr("Read running values"), [this] { readNvidia(false); });
    nvidiaBaselineButton_ = addButton(nvidia, tr("Save baseline"), [this] { readNvidia(true); });
    sleepMark_ = addButton(nvidia, tr("Mark next sleep"), [this] { markSleep(); });
    sleepMark_->setToolTip(tr("Notes the driver, kernel, GPU mode, options and video memory in use now, and matches them with the next time you put the computer to sleep. Starts no sleep and changes no setting."));
    sleepOk_ = addButton(nvidia, tr("Display returned"), [this] { answerDisplay(QStringLiteral("ok")); });
    sleepProblem_ = addButton(nvidia, tr("Display problem"), [this] { answerDisplay(QStringLiteral("problem")); });
    nvidiaBaseline_ = savedObject(NvidiaBaseline);
    nvidiaRecords_ = savedObject(NvidiaChanges);
    nvidiaErrors_ = savedObject(NvidiaErrors).value(QStringLiteral("periods")).toArray();
    sleepTrials_ = savedObject(NvidiaSleep).value(QStringLiteral("trials")).toArray();
    if (!sleepTrials_.isEmpty() && sleepTrials_.last().toObject().value(QStringLiteral("state")).toString().isEmpty())
        nvidia.status->setText(tr("A sleep is marked. Read the running values after the computer wakes."));
    else if (!nvidiaRecords_.isEmpty()) nvidia.status->setText(tr("Tracked driver option changes: %1. Read the running values to see whether they were loaded.").arg(QStringList(nvidiaRecords_.keys()).join(QStringLiteral(", "))));
    else if (!nvidiaBaseline_.isEmpty()) nvidia.status->setText(tr("A local NVIDIA baseline is saved."));

    auto &limits = addTab(Limits, tr("Power Limit Drift"),
        tr("Use this test when CPU or GPU power limits change unexpectedly. First observe with the charger and profile steady. Repeat while changing one of them to see which limits follow it. For a change that comes rarely, observe for 30 or 60 minutes; the observation goes on while you use other pages."));
    limitsLength_ = new QComboBox(limits.widget);
    limitsLength_->setAccessibleName(tr("Length of the observation"));
    for (int minutes : {1, 5, 15, 30, 60}) limitsLength_->addItem(tr("%1 min").arg(minutes), minutes);
    limits.controls->insertWidget(0, limitsLength_);
    limitsGpu_ = new QCheckBox(tr("Live GPU readings"), limits.widget);
    limitsGpu_->setToolTip(tr("Reads GPU power, the driver's limit, load and temperature through NVML and the speed and errors of its PCIe link with every sample, only while the GPU is already awake. The GPU cannot go to sleep while this runs. Off: the GPU is left alone."));
    limits.controls->insertWidget(1, limitsGpu_);
    limitsStart_ = addButton(limits, tr("Start observation"), [this] { startWatch(); });
    limitsStop_ = addButton(limits, tr("Stop"), [this] { watch_->stop(); });
    limitsLoad_ = new QComboBox(limits.widget);
    limitsLoad_->setAccessibleName(tr("What is running now"));
    limitsLoad_->setToolTip(tr("Choose this when you start or stop a load yourself. The report compares the readings under each load."));
    for (const auto load : {healthtesting::Load::None, healthtesting::Load::Cpu, healthtesting::Load::Combined}) limitsLoad_->addItem(healthtesting::loadName(load));
    limits.controls->insertWidget(limits.controls->count() - 1, limitsLoad_);
    connect(limitsLoad_, &QComboBox::activated, this, [this](int load) {
        if (watch_) watch_->log().setLoad(QDateTime::currentDateTime(), healthtesting::Load(load));
    });
    addButton(limits, tr("Adapter history (HC18)"), [this] { Q_EMIT openAdapterHistory(); });

    for (const auto &[index, section] : QList<QPair<Index, QString>>{
            {Pcie, QStringLiteral("pcie")}, {Nvme, QStringLiteral("nvme")},
            {Nvidia, QStringLiteral("nvidia")}, {Limits, QStringLiteral("limits")}}) {
        editButtons_ << addButton(panes_[index], tr("Edit settings…"), [this, section] { openKnobs(section); });
    }
    journal_ = new QPushButton(tr("Experiment journal"), pcie.widget);
    journal_->setToolTip(tr("Show every finished A/B experiment and how often repeats agreed."));
    pcie.controls->addWidget(journal_);
    connect(journal_, &QPushButton::clicked, this, &TestingPage::showJournal);

    auto &wmi = addTab(Wmi, tr("WMI Events"),
        tr("Use this test to troubleshoot a hotkey or a charger notification. Capture a quiet window first, then trigger the selected action once in each of at least two action windows. Compare the events, the keys the desktop receives and any resulting profile change."));
    wmiAction_ = new QComboBox(wmi.widget);
    wmiAction_->setAccessibleName(tr("Action to correlate"));
    wmiAction_->addItems({QStringLiteral("Fn+Q"), QStringLiteral("Fn+Space"), tr("Camera switch"), tr("Charger change"), tr("Other single action")});
    wmi.controls->insertWidget(0, wmiAction_);
    wmiIdleButton_ = addButton(wmi, tr("Capture quiet window"), [this] { startWmi(true); });
    wmiActionButton_ = addButton(wmi, tr("Capture action window"), [this] { startWmi(false); });
    wmiStop_ = addButton(wmi, tr("Stop"), [this] { stopWmi(false); });
    connect(wmiAction_, &QComboBox::currentIndexChanged, this, [this] {
        actionWindows_.clear();
        showWmi();
    });
    auto &sleep = addTab(Sleep, tr("Sleep"),
        tr("Use this test when something is missing or behaves differently after sleep, or after changing a PCIe, NVMe or NVIDIA setting. The machine sleeps for about 40 seconds and wakes itself, as often as you choose. Every device and setting is compared with its state before the first sleep."));
    sleepCount_ = new QComboBox(sleep.widget);
    sleepCount_->setAccessibleName(tr("Number of sleeps"));
    for (int count : {1, 3, 10, 20}) sleepCount_->addItem(tr("Sleeps: %1").arg(count), count);
    sleep.controls->insertWidget(0, sleepCount_);
    sleepStart_ = addButton(sleep, tr("Start sleep test…"), [this] { startSleep(); });
    sleepStop_ = addButton(sleep, tr("Stop"), [this] {
        sleep_->stop();
        sleepStop_->setEnabled(false);
        panes_[Sleep].status->setText(tr("Stopping. If the machine is already on its way to sleep, it still wakes itself."));
    });
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        cancelSampling();
        if (receiver_) stopWmi(false);
        if (index == Wmi) showWmi();
    });

    auto *lockedAppearance = new QGraphicsOpacityEffect(this);
    lockedAppearance->setOpacity(0.55);
    setGraphicsEffect(lockedAppearance);
    timer_->setInterval(SampleIntervalMs);
    connect(timer_, &QTimer::timeout, this, &TestingPage::tick);
    wmiTimer_->setSingleShot(true);
    connect(wmiTimer_, &QTimer::timeout, this, [this] { stopWmi(true); });
    auto &lock = unlock::Manager::instance();
    connect(&lock, &unlock::Manager::changed, this, &TestingPage::setUnlocked);
    setUnlocked(lock.unlocked());
}

TestingPage::Pane &TestingPage::addTab(Index index, const QString &name, const QString &guide) {
    auto &pane = panes_[index];
    pane.widget = new QWidget(tabs_);
    pane.guide = guide;
    auto *layout = new QVBoxLayout(pane.widget);
    layout->setContentsMargins(8, 8, 8, 4);
    layout->addWidget(note(guide, pane.widget));
    pane.controls = new QHBoxLayout;
    pane.controls->addStretch(1);
    layout->addLayout(pane.controls);
    pane.status = note(tr("Ready to capture."), pane.widget);
    layout->addWidget(pane.status);
    pane.view = new DiagReportView(pane.widget);
    pane.view->setCompact(true);
    layout->addWidget(pane.view, 1);
    tabs_->addTab(pane.widget, name);
    return pane;
}

void TestingPage::showReport(Index index, diag::Report report) {
    report.about = panes_[index].guide;
    report.limits.prepend(tr("Experimental evidence. Readings require confirmation before the feature is promoted."));
    panes_[index].view->setReport(report);
}

void TestingPage::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    readChanges();
    readDrives();
    const bool crash = !changes_.crashed.isEmpty()
        && testingSettings().value(QStringLiteral("healthTesting/dismissedCrash")).toString() != changes_.crashedBoot;
    notice_->setVisible(crash);
    dismissCrash_->setVisible(crash);
    if (!crash) return;
    QStringList lines{tr("An earlier session ended unexpectedly while Testing changes were in effect. The restart reset them."),
                      tr("Last change: %1").arg(changes_.crashed.first())};
    if (changes_.crashed.size() > 1) lines << tr("Also in effect: %1").arg(changes_.crashed.mid(1).join(QStringLiteral("; ")));
    notice_->setText(lines.join(QLatin1Char('\n')));
}

void TestingPage::readChanges() {
    changes_ = healthtesting::changeLog();
    restoreAll_->setToolTip(changes_.active.isEmpty() ? tr("Testing has changed nothing that is still in effect.")
                                                      : changes_.active.join(QLatin1Char('\n')));
    updateControls();
}

void TestingPage::restoreAll() {
    if (restoring_ || privileged::coSearchActive()) return;
    restoring_ = true;
    dismissCrash_->hide();
    notice_->setText(tr("Restoring the original values…"));
    notice_->show();
    updateControls();
    privileged::runUntilExit(privileged::helperPath(QStringLiteral("tune-helper")),
        QJsonObject{{"op", "testing_restore"}, {"all", true}}, this, [this](const privileged::Result &result) {
            restoring_ = false;
            const auto results = result.json.value("results").toArray();
            const bool saved = std::any_of(results.cbegin(), results.cend(), [](const QJsonValue &row) { return row.toObject().value("kind") == QLatin1String("nvidia"); });
            notice_->setText(!result.ok() ? result.message() : saved
                ? tr("All original values are back. For NVIDIA options this is the saved value; the running module keeps its value until the driver is loaded again.")
                : tr("All original values are back."));
            if (!results.isEmpty()) {
                auto *dialog = new QDialog(this);
                dialog->setAttribute(Qt::WA_DeleteOnClose);
                dialog->setWindowTitle(tr("Restored Values"));
                dialog->resize(900, 420);
                auto *view = new DiagReportView(dialog);
                view->setCompact(true);
                view->setReport(healthtesting::restoreReport(results));
                (new QVBoxLayout(dialog))->addWidget(view);
                dialog->open();
            }
            const auto overrides = changes_.nvidia;
            readChanges();
            for (const auto &change : overrides)
                if (!changes_.nvidia.contains(change))
                    trackNvidia(change.value("id").toString(), change.value("applied").toArray().at(0).toString(),
                                change.value("original").toArray().at(0).toString());
        }, 175000);
}

void TestingPage::hideEvent(QHideEvent *event) {
    cancelSampling();
    if (receiver_) stopWmi(false);
    enableWrites_->setChecked(false);
    QWidget::hideEvent(event);
}

void TestingPage::setUnlocked(bool unlocked) {
    if (!unlocked) {
        ++lockEpoch_;
        cancelSampling();
        if (receiver_) stopWmi(false);
        enableWrites_->setChecked(false);
    } else {
        const auto inventory = healthtesting::wmiInventory();
        if (inventory != wmiInventory_) {
            wmiInventory_ = inventory;
            idleWindow_ = {};
            actionWindows_.clear();
        }
        showWmi();
    }
    graphicsEffect()->setEnabled(!unlocked);
    setEnabled(unlocked);
    updateControls();
    setToolTip(unlocked ? QString() : tr("Unlock Centurion with your PIN to use Testing."));
}

void TestingPage::updateControls() {
    const bool sampling = mode_ != Capture::Idle || samplingWorker_ || sleep_;
    restoreAll_->setEnabled(!changes_.active.isEmpty() && !sampling && !restoring_);
    for (auto *button : editButtons_) button->setEnabled(enableWrites_->isChecked() && !restoring_ && !sampling && !nvmeBusy_ && !nvidiaBusy_ && !receiver_);
    linkRead_->setEnabled(!sampling);
    linkA_->setEnabled(!sampling);
    linkB_->setEnabled(!sampling);
    latency_->setEnabled(!sampling);
    journal_->setEnabled(!sampling);
    for (int i = 0; i < 2; ++i) linkLatency_[i]->setEnabled(!sampling && linkRuns_[i].captureOrder != 0);
    linkStop_->setEnabled(mode_ == Capture::LinkA || mode_ == Capture::LinkB || mode_ == Capture::LinkRegisters || mode_ == Capture::Experiment);
    limitsLength_->setEnabled(!watch_);
    limitsStart_->setEnabled(!watch_);
    limitsStop_->setEnabled(watch_);
    limitsGpu_->setEnabled(!watch_);
    limitsLoad_->setEnabled(watch_);
    nvmeRead_->setEnabled(!nvmeBusy_ && !sampling);
    nvmeDrive_->setEnabled(!sampling);
    nvmeLoadStart_->setEnabled(!sampling && !nvmeBusy_ && nvmeDrive_->count() > 0);
    nvmeLoadStop_->setEnabled(mode_ == Capture::NvmeLoad);
    nvidiaRead_->setEnabled(!nvidiaBusy_);
    nvidiaBaselineButton_->setEnabled(!nvidiaBusy_);
    sleepCount_->setEnabled(!sleep_);
    sleepStart_->setEnabled(!operationActive());
    sleepStop_->setEnabled(sleep_);
    wmiIdleButton_->setEnabled(!receiver_ && !sleep_);
    wmiActionButton_->setEnabled(!receiver_ && !sleep_ && idleWindow_.complete);
    const auto trial = sleepTrials_.isEmpty() ? QJsonObject{} : sleepTrials_.last().toObject();
    const QString state = trial.value(QStringLiteral("state")).toString(), display = trial.value(QStringLiteral("display")).toString();
    sleepMark_->setText(!trial.isEmpty() && state.isEmpty() ? tr("Cancel sleep mark") : tr("Mark next sleep"));
    sleepMark_->setEnabled(!nvidiaBusy_);
    sleepOk_->setEnabled(!nvidiaBusy_ && state == QLatin1String("resumed") && display != QLatin1String("ok"));
    sleepProblem_->setEnabled(!nvidiaBusy_ && state == QLatin1String("resumed") && display != QLatin1String("problem"));
    wmiStop_->setEnabled(receiver_);
    wmiAction_->setEnabled(!receiver_);
}

void TestingPage::openKnobs(const QString &section) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (!enableWrites_->isChecked() || mode_ != Capture::Idle || samplingWorker_ || nvmeBusy_ || nvidiaBusy_ || receiver_) return;
    auto *dialog = new TestingKnobDialog(section, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::finished, this, &TestingPage::readChanges);
    connect(dialog, &TestingKnobDialog::compareRequested, this, &TestingPage::startExperiment);
    connect(enableWrites_, &QCheckBox::toggled, dialog, [dialog](bool unlocked) {
        if (!unlocked) dialog->revoke();
    });
    connect(dialog, &TestingKnobDialog::nvidiaSaved, this, &TestingPage::trackNvidia);
    dialog->open();
}

bool TestingPage::operationActive() const {
    if (mode_ != Capture::Idle || samplingWorker_ || nvmeBusy_ || nvidiaBusy_ || receiver_ || restoring_ || sleep_) return true;
    for (auto *dialog : findChildren<TestingKnobDialog *>())
        if (dialog->operationActive()) return true;
    return false;
}

void TestingPage::capture(Capture mode) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (mode_ != Capture::Idle || samplingWorker_) return;
    power_.clear();
    readLink(mode, true);
}

void TestingPage::tick() {
    if (mode_ == Capture::Idle || mode_ == Capture::LinkRegisters) return;
    if (samplingWorker_) {
        if (clock_.elapsed() < CaptureMaxMs) return;
        cancelSampling();
        panes_[Pcie].status->setText(tr("Battery sampling timed out."));
        return;
    }
    samplingWorker_ = true;
    const auto seq = samplingGeneration_;
    readInBackground(this, [] { return healthtesting::powerSample(); }, [this, seq](healthtesting::PowerSample sample) {
        samplingWorker_ = false;
        if (seq == samplingGeneration_) {
            const bool discharging = sample.watts.has_value();
            power_.append(std::move(sample));
            const auto readings = healthtesting::newReadings(power_).size();
            showReadings();
            if (clock_.elapsed() >= CaptureMaxMs || (clock_.elapsed() >= CaptureMinMs && (!discharging || readings >= healthtesting::MinReadings)))
                readLink(mode_, false);
        }
        updateControls();
    });
}

void TestingPage::showReadings() {
    panes_[Pcie].status->setText(tr("Measuring, %1 s. New battery readings: %2, at least %3 needed.")
        .arg(clock_.elapsed() / 1000).arg(healthtesting::newReadings(power_).size()).arg(healthtesting::MinReadings));
}

void TestingPage::readLink(Capture mode, bool start) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (samplingWorker_ || (mode == Capture::LinkState && mode_ != Capture::Idle)) return;
    timer_->stop();
    mode_ = Capture::LinkRegisters;
    const auto seq = ++samplingGeneration_;
    samplingWorker_ = true;
    updateControls();
    panes_[Pcie].status->setText(tr("Reading PCIe settings and state…"));
    snapshotLink(mode != Capture::LinkState, [this, mode, seq, start](healthtesting::LinkRun run, auto capturedAt) {
        samplingWorker_ = false;
        if (seq == samplingGeneration_) {
            mode_ = Capture::Idle;
            if (mode == Capture::LinkState) {
                showReport(Pcie, healthtesting::pcieState(run));
                panes_[Pcie].status->setText(tr("PCIe state read complete."));
            } else if (start) {
                linkStart_ = std::move(run.snapshot);
                linkStartError_ = std::move(run.targetsError);
                linkStartedAt_ = capturedAt;
                power_ = std::move(run.power);
                mode_ = mode;
                clock_.start();
                timer_->start();
                showReadings();
            } else {
                run.captureOrder = seq;
                run.start = std::move(linkStart_);
                if (run.targetsError.isEmpty()) run.targetsError = std::move(linkStartError_);
                // Reading the links may have woken devices: the closing sample
                // confirms the power context only.
                run.closingPower = std::move(run.power.first());
                run.power = power_;
                run.windowMs = std::chrono::duration_cast<std::chrono::milliseconds>(capturedAt - linkStartedAt_).count();
                const int index = mode == Capture::LinkA ? 0 : 1;
                linkRuns_[index] = std::move(run);
                showWorkloads();
                showReport(Pcie, healthtesting::pcieComparison(linkRuns_[0], linkRuns_[1]));
                panes_[Pcie].status->setText(tr("Capture %1 complete. New battery readings: %2.")
                    .arg(index == 0 ? QStringLiteral("A") : QStringLiteral("B")).arg(healthtesting::newReadings(power_).size()));
            }
        }
        updateControls();
    });
}

void TestingPage::showWorkloads() {
    for (int i = 0; i < 2; ++i) {
        const auto &workload = linkRuns_[i].workload;
        const auto name = i == 0 ? QStringLiteral("A") : QStringLiteral("B");
        linkLatency_[i]->setText(workload ? tr("%1 · %2, readings: %3").arg(name, healthtesting::workloadName(workload->kind)).arg(workload->values.size())
                                          : tr("Enter latency for %1…").arg(name));
    }
}

void TestingPage::enterWorkload(int index) {
    using healthtesting::Workload;
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Workload Latency, Capture %1").arg(index == 0 ? QStringLiteral("A") : QStringLiteral("B")));
    dialog->resize(520, 440);
    auto *layout = new QVBoxLayout(dialog);
    layout->addWidget(note(tr("Paste the latencies another program measured during this capture, one number per line. A point or a comma marks decimals. Use the same kind and unit for A and B."), dialog));
    auto *kind = new QComboBox(dialog), *unit = new QComboBox(dialog);
    for (const auto item : {Workload::Kind::Disk, Workload::Kind::Network, Workload::Kind::Frame, Workload::Kind::Other}) kind->addItem(healthtesting::workloadName(item), int(item));
    unit->addItem(QStringLiteral("µs"), int(Workload::Unit::Us));
    unit->addItem(QStringLiteral("ms"), int(Workload::Unit::Ms));
    unit->addItem(tr("s"), int(Workload::Unit::S));
    unit->setCurrentIndex(1);
    auto *form = new QFormLayout;
    form->addRow(tr("Measured"), kind);
    form->addRow(tr("Unit"), unit);
    layout->addLayout(form);
    auto *numbers = new QPlainTextEdit(dialog);
    numbers->setAccessibleName(tr("Latencies, one per line"));
    layout->addWidget(numbers, 1);
    auto *problem = note({}, dialog);
    layout->addWidget(problem);
    if (const auto &old = linkRuns_[index].workload ? linkRuns_[index].workload : linkRuns_[1 - index].workload) { // B starts with A's kind and unit
        kind->setCurrentIndex(kind->findData(int(old->kind)));
        unit->setCurrentIndex(unit->findData(int(old->unit)));
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
    auto *open = buttons->addButton(tr("Open file…"), QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    const auto tooLong = tr("Too long. At most 1 MiB and %1 lines are read.").arg(healthtesting::MaxWorkloadLines);
    connect(open, &QPushButton::clicked, dialog, [this, dialog, numbers, problem, tooLong] {
        const auto path = QFileDialog::getOpenFileName(dialog, tr("Open Latencies"));
        if (path.isEmpty()) return;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) { problem->setText(file.errorString()); return; }
        const auto text = file.read((1 << 20) + 1);
        problem->setText(text.size() > 1 << 20 ? tooLong : QString());
        if (text.size() <= 1 << 20) numbers->setPlainText(QString::fromUtf8(text));
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, index, order = linkRuns_[index].captureOrder, kind, unit, numbers, problem, tooLong] {
        const auto read = healthtesting::workload(numbers->toPlainText(), Workload::Kind(kind->currentData().toInt()), Workload::Unit(unit->currentData().toInt()));
        if (!read) { problem->setText(tooLong); return; }
        if (read->values.isEmpty() && read->invalid) { problem->setText(tr("No line is a number.")); return; }
        dialog->accept();
        if (linkRuns_[index].captureOrder != order) return; // another capture has taken its place
        linkRuns_[index].workload = read->values.isEmpty() ? std::nullopt : read;
        showWorkloads();
        showReport(Pcie, healthtesting::pcieComparison(linkRuns_[0], linkRuns_[1]));
    });
    dialog->open();
}

void TestingPage::measureLatency() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || mode_ != Capture::Idle || samplingWorker_) return;
    mode_ = Capture::LinkRegisters;
    const auto seq = ++samplingGeneration_;
    samplingWorker_ = true;
    updateControls();
    panes_[Pcie].status->setText(tr("Measuring drive latency. Leave the machine idle for about 30 seconds…"));
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "disk_latency"}}, this,
                    [this, seq](const privileged::Result &result) {
        samplingWorker_ = false;
        if (seq == samplingGeneration_) {
            mode_ = Capture::Idle;
            if (result.ok()) showReport(Pcie, healthtesting::latencyReport(result.json.value(QStringLiteral("disks")).toArray()));
            panes_[Pcie].status->setText(result.ok() ? tr("Drive latency read complete.") : result.message());
        }
        updateControls();
    }, 40000);
}

void TestingPage::showJournal() {
    bool readable = false;
    const auto runs = healthtesting::savedRuns(&readable);
    showReport(Pcie, healthtesting::runJournal(runs, readable));
    panes_[Pcie].status->setText(tr("Saved experiments: %1").arg(runs.size()));
}

void TestingPage::snapshotLink(bool power, std::function<void(healthtesting::LinkRun, std::chrono::steady_clock::time_point)> done) {
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "pcie_targets"}}, this,
                    [this, power, done = std::move(done)](const privileged::Result &result) {
        const auto speeds = result.json.value(QStringLiteral("targets")).toObject();
        const QString error = result.ok() ? QString() : result.message();
        readInBackground(this, [speeds, error, power] {
            healthtesting::LinkRun run;
            run.targetsError = error;
            const auto capturedAt = std::chrono::steady_clock::now();
            run.report = systemdiagnostics::pcieLinks({}, {}, &run.snapshot, speeds, true);
            if (power) run.power.append(healthtesting::powerSample());
            return std::make_pair(std::move(run), capturedAt);
        }, [done](auto result) { done(std::move(result.first), result.second); });
    }, 25000);
}

void TestingPage::startExperiment(const QJsonObject &write, const QString &setting, const QString &valueA, const QString &valueB) {
    if (!unlock::Manager::instance().unlocked() || !enableWrites_->isChecked() || mode_ != Capture::Idle || samplingWorker_) return;
    mode_ = Capture::Experiment;
    TestingExperiment::Readers readers;
    readers.power = [this](auto done) { readInBackground(this, [] { return healthtesting::powerSample(); }, std::move(done)); };
    readers.link = [this](auto done) { snapshotLink(false, [done](healthtesting::LinkRun run, auto) { done(std::move(run)); }); };
    experiment_ = new TestingExperiment(write, valueA, valueB, std::move(readers), {}, this);
    connect(experiment_, &TestingExperiment::progress, panes_[Pcie].status, &QLabel::setText);
    connect(experiment_, &TestingExperiment::finished, this, [this, setting, write](healthtesting::AbRun run) {
        std::exchange(experiment_, nullptr)->deleteLater();
        mode_ = Capture::Idle;
        if (run.error.isEmpty()) {
            run.setting = setting;
            const auto record = healthtesting::abRecord(run, write);
            QJsonArray runs;
            const auto unsaved = healthtesting::saveRun(record, runs);
            auto report = healthtesting::abReport(run);
            report.findings.insert(1, healthtesting::repeatFinding(runs, record));
            showReport(Pcie, std::move(report));
            panes_[Pcie].status->setText(tr("A/B experiment complete. A · %1 is active again.").arg(run.valueA)
                + (unsaved.isEmpty() ? QString() : QLatin1Char('\n') + tr("The run was not saved. %1").arg(unsaved)));
        } else panes_[Pcie].status->setText(tr("A/B experiment stopped. %1").arg(run.error));
        readChanges();
    });
    updateControls();
    experiment_->start();
}

void TestingPage::cancelSampling() {
    if (mode_ == Capture::Idle) return;
    if (experiment_) { // finished() ends it once A is back
        experiment_->stop(tr("Stopped before completion."));
        return;
    }
    if (load_) { load_->stop(); return; } // finished() ends it with what was measured
    timer_->stop();
    mode_ = Capture::Idle;
    ++samplingGeneration_;
    panes_[Pcie].status->setText(tr("Capture stopped. Previous results are available."));
    updateControls();
}

// Reads only and can take an hour: it goes on while another page is open or the PIN lock has closed.
void TestingPage::startWatch() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || watch_) return;
    const int minutes = limitsLength_->currentData().toInt();
    limitSampler_ = std::make_shared<LimitSampler>();
    limitsLoad_->setCurrentIndex(0);
    watch_ = new LimitWatch([this, gpu = limitsGpu_->isChecked()](auto done) {
        readInBackground(this, [sampler = limitSampler_, gpu] { return sampler->sample(gpu); }, std::move(done));
    },
                            minutes * 60000, minutes == 1 ? 2000 : 5000, this);
    watchChanges_ = 0;
    connect(watch_, &LimitWatch::sampled, this, [this, minutes] {
        const auto &log = watch_->log();
        panes_[Limits].status->setText(tr("Observing · %1 of %2 min · %3 samples · changes: %4")
            .arg(watch_->elapsedMs() / 60000).arg(minutes).arg(log.samples()).arg(log.changes()));
        if (std::exchange(watchChanges_, log.changes()) != log.changes()) showReport(Limits, log.report());
    });
    connect(watch_, &LimitWatch::finished, this, [this] {
        auto log = watch_->log();
        // Closing the driver session can take a moment; the last reference goes away on a worker.
        QThreadPool::globalInstance()->start([sampler = std::exchange(limitSampler_, nullptr)]() mutable { sampler.reset(); });
        if (log.samples()) showReport(Limits, log.report());
        // No closing comparison behind the PIN lock.
        if (log.samples() && unlock::Manager::instance().unlocked())
            readLimitSources([this, log](healthtesting::LimitLog::Sources sources) mutable {
                log.last = std::move(sources);
                if (!watch_) showReport(Limits, log.report());
            });
        panes_[Limits].status->setText(tr("Observation ended · %1 samples").arg(log.samples()));
        std::exchange(watch_, nullptr)->deleteLater();
        updateControls();
    });
    panes_[Limits].status->setText(tr("Observing power limits…"));
    updateControls();
    watch_->start(QFileInfo::exists(QStringLiteral("/sys/kernel/ryzen_smu_drv")) ? privileged::pkexecPath() : QString());
    readLimitSources([watch = QPointer(watch_)](healthtesting::LimitLog::Sources sources) {
        if (watch) watch->log().first = std::move(sources);
    });
}

/// The kernel's and the firmware method's value of each limit, at one end of the observation. Read-only.
void TestingPage::readLimitSources(std::function<void(healthtesting::LimitLog::Sources)> done) {
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "limit_sources"}}, this,
                    [at = QDateTime::currentDateTime(), done = std::move(done)](const privileged::Result &result) {
        done({at, result.ok() ? result.json : QJsonObject{}, result.ok() ? QString() : result.message()});
    }, 30000);
}

// Goes on when the PIN lock closes: nobody touches the machine during the test. Closing the app ends it.
void TestingPage::startSleep() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || operationActive()) return;
    const int count = sleepCount_->currentData().toInt();
    if (QMessageBox::warning(this, tr("Sleep Test"),
            tr("The machine goes to sleep and wakes itself %1 times. This takes about %2 minutes.\n\nSave your work first. If the machine does not wake, you have to hold the power button to switch it off, and unsaved work is lost.\n\nLeave the lid open and the machine alone until the test ends. Start now?")
                .arg(count).arg(qRound(count * 1.3 + 0.2)),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes || operationActive()) return;
    // The mark on the NVIDIA tab waits for the user's own sleep, not for these.
    moveSleepMark(QDateTime::currentSecsSinceEpoch() + count * 78 + 12);
    sleepRun_ = {{"cycles", count}, {"runs", QJsonArray{}}};
    sleep_ = new HelperStream(this);
    connect(sleep_, &HelperStream::line, this, [this, count](const QJsonObject &line) {
        if (line.contains(QStringLiteral("cycle"))) {
            auto runs = sleepRun_.value(QStringLiteral("runs")).toArray();
            runs.append(line);
            sleepRun_.insert(QStringLiteral("runs"), runs);
            showReport(Sleep, healthtesting::sleepReport(sleepRun_));
            if (sleepStop_->isEnabled() || !isEnabled()) panes_[Sleep].status->setText(tr("Sleep %1 of %2 is over.").arg(runs.size()).arg(count));
        } else {
            for (auto it = line.begin(); it != line.end(); ++it) sleepRun_.insert(it.key(), it.value());
            if (line.contains(QStringLiteral("mode"))) panes_[Sleep].status->setText(tr("The machine goes to sleep now and wakes itself."));
        }
    });
    connect(sleep_, &HelperStream::ended, this, &TestingPage::endSleep);
    panes_[Sleep].status->setText(tr("Starting the sleep test…"));
    updateControls();
    sleep_->start(privileged::pkexecPath(), QStringLiteral("sysadmin-helper"), {{"op", "sleep_cycles"}, {"cycles", count}});
}

void TestingPage::endSleep(const QString &error) {
    if (!sleepRun_.contains(QStringLiteral("ok"))) sleepRun_.insert(QStringLiteral("error"), error);
    showReport(Sleep, healthtesting::sleepReport(sleepRun_));
    panes_[Sleep].status->setText(tr("Sleep test ended."));
    moveSleepMark(QDateTime::currentSecsSinceEpoch());
    std::exchange(sleep_, nullptr)->deleteLater();
    updateControls();
}

void TestingPage::readDrives() {
    if (load_) return;
    const auto selected = nvmeDrive_->currentData();
    nvmeDrive_->clear();
    const auto root = QStringLiteral("/sys/class/nvme/");
    for (const auto &name : diagsrc::dir(root))
        if (diagsrc::read(root + name + QStringLiteral("/transport")) == QLatin1String("pcie"))
            nvmeDrive_->addItem(QStringLiteral("%1 · %2").arg(name, diagsrc::read(root + name + QStringLiteral("/model"))), name);
    nvmeDrive_->setCurrentIndex(std::max(0, nvmeDrive_->findData(selected)));
    updateControls();
}

void TestingPage::startLoad() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || mode_ != Capture::Idle || samplingWorker_ || nvmeBusy_) return;
    if (privileged::coSearchActive()) { panes_[Nvme].status->setText(privileged::coSearchUnavailable()); return; }
    mode_ = Capture::NvmeLoad;
    load_ = new NvmeLoad(nvmeDrive_->currentData().toString(), this);
    connect(load_, &NvmeLoad::sampled, this, &TestingPage::showLoad);
    connect(load_, &NvmeLoad::finished, this, [this] {
        const auto run = load_->run();
        std::exchange(load_, nullptr)->deleteLater();
        mode_ = Capture::Idle;
        if (!run.value("samples").toArray().isEmpty()) {
            if (loads_.size() == 10) loads_.removeFirst();
            loads_.append(run);
            showReport(Nvme, healthtesting::nvmeLoad(loads_));
        }
        const auto error = run.value("error").toString();
        panes_[Nvme].status->setText(!error.isEmpty() ? error
            : run.value("samples").toArray().isEmpty() ? tr("The drive is already at its temperature limit or reports no temperature. No load was started.")
                                                      : tr("Load test ended. Let the drive cool down before the next one."));
        updateControls();
    });
    panes_[Nvme].status->setText(tr("Starting the load test…"));
    updateControls();
    load_->start(privileged::pkexecPath());
}

void TestingPage::showLoad() {
    const auto &run = load_->run();
    QVector<LineChart::Point> temperature, speed;
    for (const auto &item : run.value("samples").toArray()) {
        const auto sample = item.toObject();
        const double t = sample.value("t").toDouble();
        const auto label = tr("%1 s").arg(t, 0, 'f', 0);
        temperature.append({t, sample.value("temp_c").toDouble(), label});
        if (sample.contains("mbs")) speed.append({t, sample.value("mbs").toDouble(), label});
    }
    nvmeTemperature_->setPoints(temperature, QStringLiteral(" °C"), QStringLiteral("celsius"));
    nvmeSpeed_->setPoints(speed, QStringLiteral(" MB/s"), QStringLiteral("mb_per_s"));
    nvmeCharts_->show();
    panes_[Nvme].status->setText(tr("Reading from %1 · %2 of %3 s · %4 °C, stops at %5 °C").arg(run.value("name").toString())
        .arg(temperature.last().x, 0, 'f', 0).arg(run.value("seconds").toInt()).arg(temperature.last().y, 0, 'f', 0).arg(run.value("limit_c").toDouble(), 0, 'f', 0));
}

void TestingPage::readNvme() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (nvmeBusy_) return;
    nvmeBusy_ = true;
    updateControls();
    panes_[Nvme].status->setText(tr("Reading controller capabilities and current thresholds…"));
    const auto epoch = lockEpoch_;
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "nvme_thermal"}}, this,
                    [this, epoch](const privileged::Result &result) {
        nvmeBusy_ = false;
        if (epoch != lockEpoch_) { updateControls(); return; }
        if (result.ok()) {
            showReport(Nvme, healthtesting::nvmeThermal(previousNvme_, result.json));
            previousNvme_ = result.json;
            panes_[Nvme].status->setText(tr("Read complete. The next reading will compare SMART counters."));
        } else panes_[Nvme].status->setText(result.message());
        updateControls();
    }, 110000);
}

void TestingPage::readNvidia(bool baseline) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (nvidiaBusy_) return;
    nvidiaBusy_ = true;
    panes_[Nvidia].status->setText(tr("Reading loaded module values…"));
    updateControls();
    const auto epoch = lockEpoch_;
    readInBackground(this, [sleep = !sleepTrials_.isEmpty()] {
        const auto snapshot = healthtesting::nvidiaSnapshot();
        return std::make_tuple(snapshot, sleep ? sleepEvidence() : healthtesting::SleepEvidence{}, errorReading(snapshot));
    }, [this, baseline, epoch](auto read) {
        // The configured values: every modprobe.d file and the kernel command line. Read as the user.
        userhelper::runProgram(privileged::helperPath(QStringLiteral("tune-helper")), {}, QJsonObject{{"op", "nvreg_describe"}}, this,
                               [this, baseline, epoch, snapshot = std::get<0>(read), sleep = std::get<1>(read), errors = std::get<2>(read)](const QJsonObject &config) {
            nvidiaBusy_ = false;
            if (epoch != lockEpoch_) { updateControls(); return; }
            nvidiaNow_ = snapshot;
            nvidiaConfig_ = config;
            if (baseline) {
                bool readable = false;
                const auto fields = nvidiaNow_.value(QStringLiteral("options")).toObject();
                for (const auto &item : fields) readable |= !item.toObject().value(QStringLiteral("value")).toString().isEmpty();
                if (readable) {
                    if (saveObject(NvidiaBaseline, nvidiaNow_)) {
                        nvidiaBaseline_ = nvidiaNow_;
                        // A new starting point ends the experiments of earlier boots. A change saved in this boot still waits.
                        for (const auto &name : nvidiaRecords_.keys())
                            if (nvidiaRecords_.value(name).toObject().value(QStringLiteral("boot")) != nvidiaNow_.value(QStringLiteral("boot"))) nvidiaRecords_.remove(name);
                        saveObject(NvidiaChanges, nvidiaRecords_);
                        panes_[Nvidia].status->setText(tr("Saved as the comparison baseline."));
                    } else panes_[Nvidia].status->setText(tr("Could not save the local baseline."));
                } else panes_[Nvidia].status->setText(tr("No readable options to save."));
            } else panes_[Nvidia].status->setText(tr("Read complete."));
            if (const auto resolved = healthtesting::sleepResolve(sleepTrials_, sleep); resolved != sleepTrials_) {
                sleepTrials_ = resolved;
                saveSleepTrials();
            }
            nvidiaErrors_ = healthtesting::errorPeriods(nvidiaErrors_, errors);
            saveObject(NvidiaErrors, QJsonObject{{"periods", nvidiaErrors_}});
            showNvidia();
            updateControls();
        });
    });
}

void TestingPage::showNvidia() {
    auto report = healthtesting::nvidiaOptions(nvidiaBaseline_, nvidiaNow_, nvidiaConfig_, nvidiaRecords_);
    healthtesting::errorRates(nvidiaErrors_, report);
    healthtesting::sleepTrials(sleepTrials_, report);
    showReport(Nvidia, report);
}

bool TestingPage::saveSleepTrials() {
    while (sleepTrials_.size() > MaxSleepTrials) sleepTrials_.removeFirst();
    if (saveObject(NvidiaSleep, QJsonObject{{"trials", sleepTrials_}})) return true;
    panes_[Nvidia].status->setText(tr("The sleep trials could not be saved."));
    return false;
}

/// A waiting mark takes no sleep before `from`, nor a failed attempt counted until now.
void TestingPage::moveSleepMark(qint64 from) {
    if (sleepTrials_.isEmpty()) return;
    auto trial = sleepTrials_.last().toObject();
    if (!trial.value(QStringLiteral("state")).toString().isEmpty()) return;
    trial.insert(QStringLiteral("t"), from);
    trial.insert(QStringLiteral("fail"), diagsrc::read(QStringLiteral("/sys/power/suspend_stats/fail"), 32));
    sleepTrials_.replace(sleepTrials_.size() - 1, trial);
    saveSleepTrials();
}

/// Leaves a mark for the user's next sleep, or takes a waiting one back. Never starts a sleep.
void TestingPage::markSleep() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || nvidiaBusy_) return;
    if (!sleepTrials_.isEmpty() && sleepTrials_.last().toObject().value(QStringLiteral("state")).toString().isEmpty()) {
        sleepTrials_.removeLast();
        panes_[Nvidia].status->setText(tr("Sleep mark removed."));
        saveSleepTrials();
        if (!nvidiaNow_.isEmpty()) showNvidia();
        updateControls();
        return;
    }
    nvidiaBusy_ = true;
    updateControls();
    readInBackground(this, sleepTrialStart, [this, epoch = lockEpoch_](QJsonObject trial) {
        nvidiaBusy_ = false;
        if (epoch != lockEpoch_) { updateControls(); return; }
        sleepTrials_.append(trial);
        if (saveSleepTrials()) readNvidia(false);
        else updateControls();
    });
}

void TestingPage::answerDisplay(const QString &answer) {
    auto trial = sleepTrials_.last().toObject();
    trial.insert(QStringLiteral("display"), answer);
    sleepTrials_.replace(sleepTrials_.size() - 1, trial);
    saveSleepTrials();
    if (!nvidiaNow_.isEmpty()) showNvidia();
    updateControls();
}

void TestingPage::trackNvidia(const QString &name, const QString &old, const QString &saved) {
    nvidiaRecords_ = healthtesting::nvidiaTrack(nvidiaRecords_, name, old, saved, healthtesting::nvidiaSnapshot());
    if (saveObject(NvidiaChanges, nvidiaRecords_)) readNvidia(false);
    else panes_[Nvidia].status->setText(tr("The change was saved, but it cannot be tracked after a restart."));
}

void TestingPage::startWmi(bool idle) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (receiver_) return;
    const auto inventory = healthtesting::wmiInventory();
    if (inventory != wmiInventory_) {
        wmiInventory_ = inventory;
        idleWindow_ = {};
        actionWindows_.clear();
        showWmi();
        updateControls();
        if (!idle) {
            panes_[Wmi].status->setText(tr("The WMI inventory changed. Capture a new quiet window."));
            return;
        }
    }
    receiver_ = new AcpiEvents(this);
    if (!receiver_->active()) {
        delete std::exchange(receiver_, nullptr);
        panes_[Wmi].status->setText(tr("ACPI netlink notifications are unavailable."));
        return;
    }
    capturingIdle_ = idle;
    currentWindow_ = {};
    connect(receiver_, &AcpiEvents::captureGap, this, [this] { if (wmiTimer_->isActive()) ++currentWindow_.gaps; });
    connect(receiver_, &AcpiEvents::notification, this, [this](const QString &cls, const QString &id, uint type, uint, uint) {
        if (!wmiTimer_->isActive() || !healthtesting::wmiNotification(cls, id)) return;
        const healthtesting::WmiEvent key{cls, id, type};
        if (currentWindow_.counts.size() >= 128 && !currentWindow_.counts.contains(key)) {
            ++currentWindow_.gaps;
            return;
        }
        if (++currentWindow_.counts[key] == 1)
            currentWindow_.firstMs.insert(key, wmiClock_.elapsed());
    });
    // The window opens when the key reader has answered, with its device list or with why there are no keys.
    hotkeys_ = new HelperStream(this);
    connect(hotkeys_, &HelperStream::line, this, [this](const QJsonObject &line) {
        const auto error = line.value(QStringLiteral("error")).toString();
        if (!error.isEmpty()) currentWindow_.keyError = error;
        else if (line.contains(QStringLiteral("devices"))) beginWmiWindow();
        else if (!wmiTimer_->isActive()) return;
        else if (line.contains(QStringLiteral("gap"))) ++currentWindow_.gaps;
        else if (const auto name = healthtesting::keyName(line); !name.isEmpty()) {
            auto &seen = currentWindow_.keys[{line.value(QStringLiteral("device")).toString(), name}];
            if (++seen.count == 1) seen.firstMs = wmiClock_.elapsed();
        }
    });
    connect(hotkeys_, &HelperStream::ended, this, [this](const QString &error) {
        if (currentWindow_.keyError.isEmpty()) currentWindow_.keyError = error;
        if (!wmiTimer_->isActive()) beginWmiWindow();
    });
    panes_[Wmi].status->setText(tr("Preparing the capture…"));
    updateControls();
    hotkeys_->start(privileged::pkexecPath(), QStringLiteral("health-reader"), {{"op", "hotkeys"}});
}

void TestingPage::beginWmiWindow() {
    currentWindow_.before = healthtesting::powerSample();
    wmiClock_.start();
    wmiTimer_->start(WmiWindowMs);
    panes_[Wmi].status->setText(capturingIdle_ ? tr("Keep the machine quiet for five seconds.")
                                             : tr("Trigger %1 once in the next five seconds.").arg(wmiAction_->currentText()));
}

void TestingPage::stopWmi(bool complete) {
    if (!receiver_) return;
    wmiTimer_->stop();
    delete std::exchange(receiver_, nullptr);
    delete std::exchange(hotkeys_, nullptr);
    if (complete) {
        currentWindow_.complete = true;
        currentWindow_.elapsedMs = wmiClock_.elapsed();
        currentWindow_.after = healthtesting::powerSample();
        if (capturingIdle_) {
            idleWindow_ = std::move(currentWindow_);
            actionWindows_.clear();
        } else {
            if (actionWindows_.size() == 6) actionWindows_.removeFirst();
            actionWindows_.append(std::move(currentWindow_));
        }
    }
    panes_[Wmi].status->setText(complete ? tr("Capture window complete.") : tr("Capture window cancelled."));
    showWmi();
    updateControls();
}

void TestingPage::showWmi() {
    showReport(Wmi, healthtesting::wmiReport(wmiInventory_, idleWindow_, actionWindows_, wmiAction_->currentText()));
}
