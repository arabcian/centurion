#include "testingpage.h"
#include "testingknobdialog.h"
#include "testingsampler.h"
#include "unlock.h"

#include "acpievents.h"
#include "diagreportview.h"
#include "privileged.h"
#include "systemdiagnostics.h"
#include "userhelper.h"

#include <QApplication>
#include <QCheckBox>
#include <QMessageBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGraphicsOpacityEffect>
#include <QHideEvent>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QThreadPool>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <chrono>
#include <utility>

namespace {
constexpr int SampleIntervalMs = 2000;
constexpr int PcieSamples = 6;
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
               NvidiaSleep[] = "healthTesting/nvidiaSleep";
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
    layout->addWidget(enableWrites_);
    connect(enableWrites_, &QCheckBox::toggled, this, [this](bool on) {
        if (on && QMessageBox::warning(this, tr("Experimental Settings"),
            tr("These settings are still being evaluated. Live PCIe, NVMe, PMF and firmware changes can interrupt devices or make the system unstable. NVIDIA overrides can affect the next driver load. Save your work first and keep a record of the original values. Unlock the editors for this visit to Testing?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            enableWrites_->setChecked(false);
        }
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
        tr("Capture A and B on battery with the same profile and workload. Change one PCIe setting between captures. For ASPM or Runtime PM, keep the generation fixed. Repeat in reverse order."));
    linkRead_ = addButton(pcie, tr("Read PCIe state"), [this] { readLink(Capture::LinkState, false); });
    linkA_ = addButton(pcie, tr("Capture A"), [this] { capture(Capture::LinkA); });
    linkB_ = addButton(pcie, tr("Capture B"), [this] { capture(Capture::LinkB); });
    linkStop_ = addButton(pcie, tr("Stop"), [this] { cancelSampling(); });
    linkA_->setToolTip(tr("Take six battery readings and read PCIe settings and AER counters at both ends of the sample."));
    linkB_->setToolTip(linkA_->toolTip());
    auto *latencyForm = new QFormLayout;
    auto *latencies = new QHBoxLayout;
    for (int i = 0; i < 2; ++i) {
        const QString capture = i == 0 ? QStringLiteral("A") : QStringLiteral("B");
        auto *input = new QDoubleSpinBox(pcie.widget);
        linkLatency_[i] = input;
        input->setRange(0, 60000);
        input->setDecimals(3);
        input->setSuffix(QStringLiteral(" ms"));
        input->setSpecialValueText(tr("Not entered"));
        input->setKeyboardTracking(false);
        input->setAccessibleName(tr("Workload latency %1").arg(capture));
        input->setToolTip(tr("Optional. After each capture, enter the same workload latency statistic, such as p95 read latency or p95 network RTT."));
        latencies->addWidget(new QLabel(capture, pcie.widget));
        latencies->addWidget(input);
        connect(input, &QDoubleSpinBox::valueChanged, this, [this, i](double value) {
            linkRuns_[i].latencyMs = value > 0 ? std::optional<double>(value) : std::nullopt;
            showReport(Pcie, healthtesting::pcieComparison(linkRuns_[0], linkRuns_[1]));
        });
    }
    latencies->addStretch(1);
    latencyForm->addRow(tr("Workload latency"), latencies);
    qobject_cast<QVBoxLayout *>(pcie.widget->layout())->insertLayout(1, latencyForm);

    auto &nvme = addTab(Nvme, tr("NVMe Thermal"),
        tr("Read once at idle and again after the same storage workload. Compare thermal headroom and new throttling transitions. If you adjust HCTM, repeat the workload with the new thresholds."));
    nvmeRead_ = addButton(nvme, tr("Read controllers"), [this] { readNvme(); });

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
    sleepTrials_ = savedObject(NvidiaSleep).value(QStringLiteral("trials")).toArray();
    if (!sleepTrials_.isEmpty() && sleepTrials_.last().toObject().value(QStringLiteral("state")).toString().isEmpty())
        nvidia.status->setText(tr("A sleep is marked. Read the running values after the computer wakes."));
    else if (!nvidiaRecords_.isEmpty()) nvidia.status->setText(tr("Tracked driver option changes: %1. Read the running values to see whether they were loaded.").arg(QStringList(nvidiaRecords_.keys()).join(QStringLiteral(", "))));
    else if (!nvidiaBaseline_.isEmpty()) nvidia.status->setText(tr("A local NVIDIA baseline is saved."));

    auto &limits = addTab(Limits, tr("Power Limit Drift"),
        tr("Use this test when CPU or GPU power limits change unexpectedly. First observe with the charger and profile steady. Repeat while changing one of them to see which limits follow it. Keep this page open during the observation; hiding it ends the run early."));
    limitsDuration_ = new QComboBox(limits.widget);
    limitsDuration_->setAccessibleName(tr("Observation length"));
    limitsDuration_->addItem(tr("60 seconds"), 60000);
    limitsDuration_->addItem(tr("5 minutes"), 300000);
    limitsDuration_->addItem(tr("15 minutes"), 900000);
    limits.controls->insertWidget(0, limitsDuration_);
    limitsGpu_ = new QCheckBox(tr("Live GPU readings"), limits.widget);
    limitsGpu_->setToolTip(tr("Reads GPU power, the driver's limit, load and temperature through NVML every 2 seconds, only while the GPU is already awake. The GPU cannot go to sleep while this runs. Off: only its sleep state is read."));
    limits.controls->insertWidget(1, limitsGpu_);
    limitsStart_ = addButton(limits, tr("Start observation"), [this] { capture(Capture::Limits); });
    limitsStop_ = addButton(limits, tr("Stop"), [this] { cancelSampling(healthtesting::LimitRun::Stopped); });
    limitsMark_ = addButton(limits, tr("Mark load start"), [this] { markLoad(); });
    addButton(limits, tr("Adapter history (HC18)"), [this] { Q_EMIT openAdapterHistory(); });

    for (const auto &[index, section] : QList<QPair<Index, QString>>{
            {Pcie, QStringLiteral("pcie")}, {Nvme, QStringLiteral("nvme")},
            {Nvidia, QStringLiteral("nvidia")}, {Limits, QStringLiteral("limits")}}) {
        editButtons_ << addButton(panes_[index], tr("Edit settings…"), [this, section] { openKnobs(section); });
    }

    auto &wmi = addTab(Wmi, tr("WMI Events"),
        tr("Use this test to troubleshoot a hotkey or a charger notification. Capture a quiet window first, then trigger the selected action once in each of at least two action windows. Compare the events and any resulting profile change."));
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
    const bool sampling = mode_ != Capture::Idle || samplingWorker_;
    for (auto *button : editButtons_) button->setEnabled(enableWrites_->isChecked() && !sampling && !limitSourceReads_ && !nvmeBusy_ && !nvidiaBusy_ && !receiver_);
    linkRead_->setEnabled(!sampling);
    linkA_->setEnabled(!sampling);
    linkB_->setEnabled(!sampling);
    for (int i = 0; i < 2; ++i) linkLatency_[i]->setEnabled(!sampling && linkRuns_[i].captureOrder != 0);
    linkStop_->setEnabled(mode_ == Capture::LinkA || mode_ == Capture::LinkB || mode_ == Capture::LinkRegisters);
    limitsStart_->setEnabled(!sampling && !limitSourceReads_);
    limitsDuration_->setEnabled(mode_ != Capture::Limits);
    limitsGpu_->setEnabled(mode_ != Capture::Limits);
    limitsMark_->setEnabled(mode_ == Capture::Limits);
    limitsMark_->setText(!limits_.marks.isEmpty() && limits_.marks.last().loadStarted ? tr("Mark load end") : tr("Mark load start"));
    limitsStop_->setEnabled(mode_ == Capture::Limits);
    nvmeRead_->setEnabled(!nvmeBusy_);
    nvidiaRead_->setEnabled(!nvidiaBusy_);
    nvidiaBaselineButton_->setEnabled(!nvidiaBusy_);
    const auto trial = sleepTrials_.isEmpty() ? QJsonObject{} : sleepTrials_.last().toObject();
    const QString state = trial.value(QStringLiteral("state")).toString(), display = trial.value(QStringLiteral("display")).toString();
    sleepMark_->setText(!trial.isEmpty() && state.isEmpty() ? tr("Cancel sleep mark") : tr("Mark next sleep"));
    sleepMark_->setEnabled(!nvidiaBusy_);
    sleepOk_->setEnabled(!nvidiaBusy_ && state == QLatin1String("resumed") && display != QLatin1String("ok"));
    sleepProblem_->setEnabled(!nvidiaBusy_ && state == QLatin1String("resumed") && display != QLatin1String("problem"));
    wmiIdleButton_->setEnabled(!receiver_);
    wmiActionButton_->setEnabled(!receiver_ && idleWindow_.complete);
    wmiStop_->setEnabled(receiver_);
    wmiAction_->setEnabled(!receiver_);
}

void TestingPage::openKnobs(const QString &section) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (!enableWrites_->isChecked() || mode_ != Capture::Idle || samplingWorker_ || limitSourceReads_ || nvmeBusy_ || nvidiaBusy_ || receiver_) return;
    auto *dialog = new TestingKnobDialog(section, knobUndo_, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(enableWrites_, &QCheckBox::toggled, dialog, [dialog](bool unlocked) {
        if (!unlocked) dialog->revoke();
    });
    connect(dialog, &TestingKnobDialog::nvidiaSaved, this, &TestingPage::trackNvidia);
    dialog->open();
}

bool TestingPage::operationActive() const {
    if (mode_ != Capture::Idle || samplingWorker_ || limitSourceReads_ || nvmeBusy_ || nvidiaBusy_ || receiver_) return true;
    for (auto *dialog : findChildren<TestingKnobDialog *>())
        if (dialog->operationActive()) return true;
    return false;
}

void TestingPage::capture(Capture mode) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (mode_ != Capture::Idle || samplingWorker_ || (mode == Capture::Limits && limitSourceReads_)) return;
    if (mode != Capture::Limits) {
        power_.clear();
        readLink(mode, true);
        return;
    }
    mode_ = mode;
    ++samplingGeneration_;
    clock_.start();
    limits_ = {};
    limits_.id = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    limitSampler_ = std::make_shared<LimitSampler>();
    panes_[Limits].status->setText(tr("Observing firmware limits…"));
    readLimitSources(false);
    updateControls();
    timer_->start();
    tick();
}

void TestingPage::tick() {
    if (mode_ == Capture::Idle || mode_ == Capture::LinkRegisters) return;
    if (mode_ == Capture::Limits && clock_.elapsed() >= limitsDuration_->currentData().toLongLong()) {
        cancelSampling(healthtesting::LimitRun::Completed);
        return;
    }
    if (mode_ != Capture::Limits && clock_.elapsed() >= 25000) {
        cancelSampling();
        panes_[Pcie].status->setText(tr("Battery sampling timed out."));
        return;
    }
    if (samplingWorker_) return;
    samplingWorker_ = true;
    const auto seq = samplingGeneration_;
    if (mode_ == Capture::Limits) {
        readInBackground(this, [sampler = limitSampler_, clock = clock_, gpu = limitsGpu_->isChecked()] {
            const qint64 at = clock.elapsed();
            auto sample = sampler->sample(gpu);
            sample.elapsedMs = at;
            return sample;
        }, [this, seq](healthtesting::LimitSample sample) {
            samplingWorker_ = false;
            if (seq == samplingGeneration_) {
                limits_.samples.append(std::move(sample));
                panes_[Limits].status->setText(tr("%1 s elapsed · %2 samples").arg(clock_.elapsed() / 1000).arg(limits_.samples.size()));
            }
            updateControls();
        });
    } else {
        readInBackground(this, [] { return healthtesting::powerSample(); }, [this, seq](healthtesting::PowerSample sample) {
            samplingWorker_ = false;
            if (seq == samplingGeneration_) {
                power_.append(std::move(sample));
                panes_[Pcie].status->setText(tr("Battery readings %1 / %2").arg(power_.size()).arg(PcieSamples));
                if (power_.size() == PcieSamples) readLink(mode_, false);
            }
            updateControls();
        });
    }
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
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "pcie_targets"}}, this,
                    [this, mode, seq, start](const privileged::Result &result) {
        if (seq != samplingGeneration_) {
            samplingWorker_ = false;
            updateControls();
            return;
        }
        const auto speeds = result.json.value(QStringLiteral("targets")).toObject();
        const QString error = result.ok() ? QString() : result.message();
        readInBackground(this, [speeds, error, mode] {
            healthtesting::LinkRun run;
            run.targetsError = error;
            const auto capturedAt = std::chrono::steady_clock::now();
            run.report = systemdiagnostics::pcieLinks({}, {}, &run.snapshot, speeds, true);
            if (mode != Capture::LinkState) run.power.append(healthtesting::powerSample());
            return std::make_pair(std::move(run), capturedAt);
        }, [this, mode, seq, start](auto result) {
            auto &[run, capturedAt] = result;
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
                    panes_[Pcie].status->setText(tr("Battery readings %1 / %2").arg(power_.size()).arg(PcieSamples));
                } else {
                    run.captureOrder = seq;
                    run.start = std::move(linkStart_);
                    if (run.targetsError.isEmpty()) run.targetsError = std::move(linkStartError_);
                    // The boundary reading confirms power context without adding
                    // a seventh watt sample outside the fixed six-sample series.
                    run.closingPower = std::move(run.power.first());
                    run.power = power_;
                    run.windowMs = std::chrono::duration_cast<std::chrono::milliseconds>(capturedAt - linkStartedAt_).count();
                    const int index = mode == Capture::LinkA ? 0 : 1;
                    linkRuns_[index] = std::move(run);
                    const QSignalBlocker blocker(linkLatency_[index]);
                    linkLatency_[index]->setValue(0);
                    showReport(Pcie, healthtesting::pcieComparison(linkRuns_[0], linkRuns_[1]));
                    panes_[Pcie].status->setText(mode == Capture::LinkA ? tr("Capture A complete.") : tr("Capture B complete."));
                }
            }
            updateControls();
        });
    }, 25000);
}

/// The kernel's and the firmware method's value of each limit, at one end of the run. Read-only.
void TestingPage::readLimitSources(bool atEnd) {
    ++limitSourceReads_;
    const auto epoch = lockEpoch_;
    const qint64 at = clock_.elapsed();
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "limit_sources"}}, this,
                    [this, atEnd, epoch, at, id = limits_.id](const privileged::Result &result) {
        --limitSourceReads_;
        if (epoch == lockEpoch_ && id == limits_.id) {
            auto &end = atEnd ? limits_.last : limits_.first;
            end = {result.ok() ? result.json : QJsonObject{}, result.ok() ? QString() : result.message(), at};
            if (mode_ != Capture::Limits && !limits_.samples.isEmpty()) showReport(Limits, healthtesting::firmwareLimits(limits_));
        }
        updateControls();
    }, 30000);
}

void TestingPage::markLoad() {
    if (mode_ != Capture::Limits) return;
    limits_.marks.append({clock_.elapsed(), limits_.marks.isEmpty() || !limits_.marks.last().loadStarted});
    updateControls();
}

void TestingPage::cancelSampling(healthtesting::LimitRun::End end) {
    if (mode_ == Capture::Idle) return;
    timer_->stop();
    const auto mode = std::exchange(mode_, Capture::Idle);
    ++samplingGeneration_;
    if (mode == Capture::Limits) {
        limits_.end = end;
        // Closing the driver session can take a moment; the last reference goes away on a worker.
        QThreadPool::globalInstance()->start([sampler = std::exchange(limitSampler_, nullptr)]() mutable { sampler.reset(); });
        if (!limits_.samples.isEmpty()) showReport(Limits, healthtesting::firmwareLimits(limits_));
        const auto count = limits_.samples.size();
        panes_[Limits].status->setText(end == healthtesting::LimitRun::Completed ? tr("Observation complete · %1 samples").arg(count)
            : end == healthtesting::LimitRun::Stopped ? tr("Stopped · %1 samples").arg(count)
                                                      : tr("Partial observation, ended early · %1 samples").arg(count));
        // An interrupted run has no closing read: the page may be hidden or locked now.
        if (end != healthtesting::LimitRun::Interrupted && !limits_.samples.isEmpty()) readLimitSources(true);
    } else {
        panes_[Pcie].status->setText(tr("Capture stopped. Previous results are available."));
    }
    updateControls();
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
        return std::make_pair(healthtesting::nvidiaSnapshot(), sleep ? sleepEvidence() : healthtesting::SleepEvidence{});
    }, [this, baseline, epoch](auto read) {
        // The configured values: every modprobe.d file and the kernel command line. Read as the user.
        userhelper::runProgram(privileged::helperPath(QStringLiteral("tune-helper")), {}, QJsonObject{{"op", "nvreg_describe"}}, this,
                               [this, baseline, epoch, snapshot = std::move(read.first), sleep = std::move(read.second)](const QJsonObject &config) {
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
            showNvidia();
            updateControls();
        });
    });
}

void TestingPage::showNvidia() {
    auto report = healthtesting::nvidiaOptions(nvidiaBaseline_, nvidiaNow_, nvidiaConfig_, nvidiaRecords_);
    healthtesting::sleepTrials(sleepTrials_, report);
    showReport(Nvidia, report);
}

bool TestingPage::saveSleepTrials() {
    while (sleepTrials_.size() > MaxSleepTrials) sleepTrials_.removeFirst();
    if (saveObject(NvidiaSleep, QJsonObject{{"trials", sleepTrials_}})) return true;
    panes_[Nvidia].status->setText(tr("The sleep trials could not be saved."));
    return false;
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
    currentWindow_.before = healthtesting::powerSample();
    wmiClock_.start();
    connect(receiver_, &AcpiEvents::captureGap, this, [this] { ++currentWindow_.gaps; });
    connect(receiver_, &AcpiEvents::notification, this, [this](const QString &cls, const QString &id, uint type, uint, uint) {
        if (!cls.contains(QLatin1String("wmi"), Qt::CaseInsensitive) && !id.startsWith(QLatin1String("PNP0C14"))) return;
        const healthtesting::WmiEvent key{cls, id, type};
        if (currentWindow_.counts.size() >= 128 && !currentWindow_.counts.contains(key)) {
            ++currentWindow_.gaps;
            return;
        }
        if (++currentWindow_.counts[key] == 1)
            currentWindow_.firstMs.insert(key, wmiClock_.elapsed());
    });
    panes_[Wmi].status->setText(idle ? tr("Keep the machine quiet for five seconds.")
                                   : tr("Trigger %1 once in the next five seconds.").arg(wmiAction_->currentText()));
    wmiTimer_->start(WmiWindowMs);
    updateControls();
}

void TestingPage::stopWmi(bool complete) {
    if (!receiver_) return;
    wmiTimer_->stop();
    delete std::exchange(receiver_, nullptr);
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
