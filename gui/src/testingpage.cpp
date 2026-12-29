#include "testingpage.h"
#include "glyphs.h"
#include "testingknobdialog.h"
#include "unlock.h"

#include "acpievents.h"
#include "charts.h"
#include "diagreportview.h"
#include "diagsources.h"
#include "helperstream.h"
#include "limitwatch.h"
#include "testingpresets.h"
#include "testingsampler.h"
#include "pageparts.h"
#include "theme.h"
#include "wraprow.h"
#include "nvmeload.h"
#include "privileged.h"
#include "sysinfo.h"
#include "systemdiagnostics.h"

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
constexpr char LimitsRecipe[] = "healthTesting/limitsRecipe", NvmeRuns[] = "healthTesting/nvmeRuns";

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
    auto *readOnly = note(tr("Experiments start in read-only mode. Features move to their permanent sections once repeatable tests show a benefit."), this);
    layout->addWidget(readOnly);
    enableWrites_ = new QCheckBox(tr("Unlock experimental settings"), this);
    restoreAll_ = new QPushButton(tr("Restore all original values"), this);
    glyphs::button(restoreAll_, "history");
    auto *writes = new QHBoxLayout;
    writes->addWidget(enableWrites_);
    writes->addStretch(1);
    writes->addWidget(restoreAll_);
    layout->addLayout(writes);
    if (theme::experimentalEnabled()) {
        // The page's own header names it already. One row: the lock, what it means, the way back.
        heading->hide();
        auto *remark = new pageparts::Note(720);
        remark->setText(readOnly->text());
        remark->setAlignment(Qt::AlignCenter);
        remark->setProperty("role", "muted");
        readOnly->hide();
        layout->insertWidget(0, (new pageparts::ActionBar(enableWrites_, remark, restoreAll_))->bare(pageparts::HEAD_ROW));
        layout->setContentsMargins(8, 4, 8, 6);
    }
    notice_ = note({}, this);
    dismissCrash_ = new QPushButton(tr("Dismiss"), this);
    glyphs::button(dismissCrash_, "off");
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
            tr("These settings are still being evaluated. Live PCIe, NVMe, PMF and firmware changes can interrupt devices or make the system unstable. Save your work first. PCIe and NVMe changes return to the previous value after 15 seconds unless you keep them. Unlock the editors for this visit to Misc?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            enableWrites_->setChecked(false);
        }
        if (!on && experiment_) cancelSampling();
        updateControls();
    });
    layout->addWidget(tabs_, 1);
    tabs_->setDocumentMode(!theme::experimentalEnabled());

    const int lead = theme::experimentalEnabled() ? 1 : 0;  // the stretch before the first control
    const auto addButton = [this](Pane &pane, const QString &label, auto action) {
        auto *b = new QPushButton(label, pane.widget);
        pane.controls->insertWidget(pane.controls->count() - 1, b);
        connect(b, &QPushButton::clicked, this, action);
        return b;
    };
    pcieTabs_ = new QTabWidget(tabs_);
    pcieTabs_->setDocumentMode(!theme::experimentalEnabled());
    tabs_->addTab(pcieTabs_, tr("PCIe"));
    if (theme::experimentalEnabled()) {
        addTab(PcieState, tr("Links"), tr("The speed, width and error counters of every PCIe device. Reading changes nothing."), pcieTabs_);
        addTab(PciePower, tr("Power State"), tr("The power state of every PCIe device, and whether it may switch off completely (D3cold). Reading changes nothing."), pcieTabs_);
        addTab(PciePorts, tr("Ports"), tr("The port every device hangs on: what both ends can do, and the link they run now. Reading changes nothing."), pcieTabs_);
    } else {
        addTab(PcieState, tr("Links and Power"),
            tr("Shows the speed, power state and error counters of every PCIe device, and which hardware is behind each address. Reading changes nothing."), pcieTabs_);
    }
    for (Index index : {PcieState, PciePower, PciePorts})
        if (panes_[index].widget) linkReads_ << addButton(panes_[index], tr("Read PCIe state"), [this] { readLink(Capture::LinkState, false); });
    auto &pcie = addTab(PcieCompare, tr("A/B Comparison"),
        tr("Capture A and B on battery with the same profile and workload. Change one PCIe setting between captures. For ASPM or Runtime PM, keep the generation fixed. Repeat in reverse order. Run A/B in Edit settings does the whole sequence for one setting."), pcieTabs_);
    linkA_ = addButton(pcie, tr("Capture A"), [this] { capture(Capture::LinkA); });
    linkB_ = addButton(pcie, tr("Capture B"), [this] { capture(Capture::LinkB); });
    linkStop_ = addButton(pcie, tr("Stop"), [this] { cancelSampling(); });
    linkA_->setToolTip(tr("Read the battery until it has reported enough new values, 12 to 45 seconds, and read PCIe settings and AER counters at both ends."));
    linkB_->setToolTip(linkA_->toolTip());
    auto &latency = addTab(PcieLatency, tr("Drive Latency"),
        tr("Time small reads after short and long pauses on every NVMe drive. Takes up to 30 seconds and writes nothing."), pcieTabs_);
    latency_ = addButton(latency, tr("Measure drive latency"), [this] { measureLatency(); });
    addTab(PcieJournal, tr("Experiment Journal"), tr("Every finished A/B experiment, and how often repeats agreed."), pcieTabs_);
    connect(pcieTabs_, &QTabWidget::currentChanged, this, [this] { if (pcieTabs_->currentWidget() == panes_[PcieJournal].widget) showJournal(); });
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
        tr("Read once at idle and again after the same storage workload. Compare thermal headroom and new throttling transitions. If you adjust HCTM, repeat the workload with the new thresholds. The load test runs the same reads every time and shows temperature and speed as it goes. Watch temperatures starts no load: use it for your own workload, and to compare HCTM or APST values over several runs."));
    nvmeDrive_ = new QComboBox(nvme.widget);
    nvmeDrive_->setAccessibleName(tr("Drive to load"));
    nvme.controls->insertWidget(0 + lead, nvmeDrive_);
    nvmeLoadStart_ = addButton(nvme, tr("Start load test"), [this] { startLoad(); });
    nvmeLoadStart_->setToolTip(tr("Read from the drive for three minutes and record its temperature, speed and throttling. It writes nothing and stops at the drive's warning temperature."));
    nvmeLoadStop_ = addButton(nvme, tr("Stop"), [this] { cancelSampling(); });
    nvmeRead_ = addButton(nvme, tr("Read controllers"), [this] { readNvme(); });
    nvmePin_ = addButton(nvme, tr("Pin reference"), [this] {
        nvmeReference_ = nvmeNow_;
        nvmeReferenceAt_ = nvmeReadAt_;
        panes_[Nvme].status->setText(tr("The reading of %1 is the reference now.").arg(nvmeReferenceAt_.toString(QStringLiteral("HH:mm:ss"))));
        updateControls();
    });
    nvmePin_->setToolTip(tr("The next readings are compared with the last one. Without this, they are compared with the first reading of this visit."));
    nvmeWatchButton_ = addButton(nvme, tr("Watch temperatures"), [this] { if (nvmeWatch_) endNvmeWatch(); else startNvmeWatch(false); });
    nvmeWatchButton_->setToolTip(tr("Reads the drive's sensors every 10 seconds for up to an hour while you run your own workload, or the load test. Starts no load. Goes on while you use other pages. The readings can keep the drive out of its deepest sleep state, so do not measure idle power at the same time."));
    nvmeSpeedName_ = new QLabel(tr("Read speed"), nvme.widget);
    nvmeTemperatureName_ = new QLabel(tr("Temperature"), nvme.widget);
    nvmeCharts_ = addCharts(nvme, {{&nvmeTemperature_, nvmeTemperatureName_}, {&nvmeSpeed_, nvmeSpeedName_}});
    if (theme::experimentalEnabled()) splitNvme();
    nvmeRuns_ = healthtesting::savedNvmeRuns(savedObject(NvmeRuns));
    if (!nvmeRuns_.isEmpty()) {
        showNvme();
        nvme.status->setText(tr("Saved watched runs: %1").arg(nvmeRuns_.size()));
    }

    auto &limits = addTab(Limits, tr("Power Limit Drift"),
        tr("Use this test when CPU or GPU power limits change unexpectedly. First observe with the charger and profile steady. Repeat while changing one of them to see which limits follow it. For a change that comes rarely, observe for 30 or 60 minutes; the observation goes on while you use other pages."));
    limitsLength_ = new QComboBox(limits.widget);
    limitsLength_->setAccessibleName(tr("Length of the observation"));
    for (int minutes : {1, 5, 15, 30, 60}) limitsLength_->addItem(tr("%1 min").arg(minutes), minutes);
    limits.controls->insertWidget(0 + lead, limitsLength_);
    limitsGpu_ = new QCheckBox(tr("Live GPU readings"), limits.widget);
    limitsGpu_->setToolTip(tr("Reads GPU power, the driver's limit, load and temperature through NVML and the speed and errors of its PCIe link with every sample, only while the GPU is already awake. The GPU cannot go to sleep while this runs. Off: the GPU is left alone."));
    limits.controls->insertWidget(1 + lead, limitsGpu_);
    limitsStart_ = addButton(limits, tr("Start observation"), [this] { startWatch(); });
    limitsStop_ = addButton(limits, tr("Stop"), [this] { watch_->stop(); });
    limitsSave_ = addButton(limits, tr("Save setup"), [this] { saveRecipe(); });
    limitsSave_->setToolTip(tr("Saves the length, the GPU choice, the profile, the power source and the computer model of the last observation. No command and no setting value is saved."));
    limitsRepeat_ = addButton(limits, tr("Repeat…"), [this] { repeatRecipe(); });
    limitsRepeat_->setToolTip(tr("Shows the saved setup and what is different now, before anything starts."));
    limitsRecipe_ = savedObject(LimitsRecipe);
    limitsGpuName_ = new QLabel(tr("GPU power"), limits.widget);
    limitsCharts_ = addCharts(limits, {{&limitsCpu_, new QLabel(tr("CPU package power"), limits.widget)}, {&limitsGpuPower_, limitsGpuName_}});
    if (theme::experimentalEnabled()) {
        limitsCpu_->setAccent(&theme::INFO);
        limitsGpuPower_->setAccent(&theme::OK);
        splitLimits();
    }
    limitsLoad_ = new QComboBox(limits.widget);
    limitsLoad_->setAccessibleName(tr("What is running now"));
    limitsLoad_->setToolTip(tr("Choose this when you start or stop a load yourself. The report compares the readings under each load."));
    for (const auto load : {healthtesting::Load::None, healthtesting::Load::Cpu, healthtesting::Load::Combined}) limitsLoad_->addItem(healthtesting::loadName(load));
    limits.controls->insertWidget(limits.controls->count() - 1, limitsLoad_);
    connect(limitsLoad_, &QComboBox::activated, this, [this](int load) {
        if (watch_) watch_->log().setLoad(QDateTime::currentDateTime(), healthtesting::Load(load));
    });
    limitsHistory_ = addButton(limits, tr("Adapter history (HC18)"), [this] { Q_EMIT openAdapterHistory(); });

    for (const auto &[index, section] : QList<QPair<Index, QString>>{
            {PcieState, QStringLiteral("pcie")}, {PciePower, QStringLiteral("pcie")}, {PciePorts, QStringLiteral("pcie")}, {PcieCompare, QStringLiteral("pcie")},
            {Nvme, QStringLiteral("nvme")}, {Limits, QStringLiteral("limits")}}) {
        if (panes_[index].widget) editButtons_ << addButton(panes_[index], tr("Edit settings…"), [this, section] { openKnobs(section); });
    }
    auto &wmi = addTab(Wmi, tr("WMI Events"),
        tr("Use this test to troubleshoot a hotkey or a charger notification. Capture a quiet window first, then trigger the selected action once in each of at least two action windows. Compare the events, the keys the desktop receives and any resulting profile change."));
    wmiAction_ = new QComboBox(wmi.widget);
    wmiAction_->setAccessibleName(tr("Action to correlate"));
    wmiAction_->addItems({QStringLiteral("Fn+Q"), QStringLiteral("Fn+Space"), tr("Camera switch"), tr("Charger change"), tr("Other single action")});
    wmi.controls->insertWidget(0 + lead, wmiAction_);
    wmiIdleButton_ = addButton(wmi, tr("Capture quiet window"), [this] { startWmi(true); });
    wmiActionButton_ = addButton(wmi, tr("Capture action window"), [this] { startWmi(false); });
    wmiStop_ = addButton(wmi, tr("Stop"), [this] { stopWmi(false); });
    connect(wmiAction_, &QComboBox::currentIndexChanged, this, &TestingPage::showWmi);
    auto &sleep = addTab(Sleep, tr("Sleep"),
        tr("Use this test when something is missing or behaves differently after sleep, or after changing a PCIe, NVMe or NVIDIA setting. The machine sleeps for about 40 seconds and wakes itself, as often as you choose. Every device and setting is compared with its state before the first sleep."));
    sleepCount_ = new QComboBox(sleep.widget);
    sleepCount_->setAccessibleName(tr("Number of sleeps"));
    for (int count : {1, 3, 10, 20}) sleepCount_->addItem(tr("Sleeps: %1").arg(count), count);
    sleep.controls->insertWidget(0 + lead, sleepCount_);
    sleepStart_ = addButton(sleep, tr("Start sleep test…"), [this] { startSleep(); });
    sleepStop_ = addButton(sleep, tr("Stop"), [this] {
        sleep_->stop();
        sleepStop_->setEnabled(false);
        panes_[Sleep].status->setText(tr("Stopping. If the machine is already on its way to sleep, it still wakes itself."));
    });
    presets_ = new TestingPresets(tabs_);
    tabs_->addTab(presets_, tr("Presets"));
    connect(presets_, &TestingPresets::changed, this, &TestingPage::readChanges);
    connect(tabs_, &QTabWidget::currentChanged, this, [this] {
        cancelSampling();
        if (receiver_) stopWmi(false);
        if (tabs_->currentWidget() == panes_[Wmi].widget) showWmi();
    });

    if (theme::richGraphics()) {
        auto *lockedAppearance = new QGraphicsOpacityEffect(this);
        lockedAppearance->setOpacity(0.55);
        setGraphicsEffect(lockedAppearance);
    }
    timer_->setInterval(SampleIntervalMs);
    connect(timer_, &QTimer::timeout, this, &TestingPage::tick);
    wmiTimer_->setSingleShot(true);
    connect(wmiTimer_, &QTimer::timeout, this, [this] { stopWmi(true); });
    nvmeWatchTimer_ = new QTimer(this);
    nvmeWatchTimer_->setInterval(healthtesting::NvmeWatchIntervalMs);
    connect(nvmeWatchTimer_, &QTimer::timeout, this, &TestingPage::sampleNvme);
    auto &lock = unlock::Manager::instance();
    connect(&lock, &unlock::Manager::changed, this, &TestingPage::setUnlocked);
    // In the order of the tabs, then what each button does.
    glyphs::tabs(tabs_, {"link", "disk", "limit", "terminal", "moon", "star"});
    if (theme::experimentalEnabled()) glyphs::tabs(pcieTabs_, {"link", "power", "plug", "compare", "clock", "note"});
    else glyphs::tabs(pcieTabs_, {"link", "compare", "clock", "note"});
    for (auto *b : std::as_const(linkReads_)) glyphs::button(b, "sync");
    glyphs::button(nvmeRead_, "sync");
    for (auto *b : {linkStop_, nvmeLoadStop_, limitsStop_, wmiStop_, sleepStop_}) glyphs::button(b, "stop");
    for (auto *b : {nvmeLoadStart_, limitsStart_, wmiActionButton_, sleepStart_, limitsRepeat_}) glyphs::button(b, "play");
    for (auto *b : {linkA_, linkB_, limitsSave_}) glyphs::button(b, "save");
    glyphs::button(nvmePin_, "star");
    glyphs::button(latency_, "clock");
    glyphs::button(nvmeWatchButton_, "temp");
    glyphs::button(wmiIdleButton_, "moon");
    for (auto *b : std::as_const(editButtons_)) glyphs::button(b, "sliders");
    if (theme::experimentalEnabled()) arrangeBars();
    setUnlocked(lock.unlocked());
}

/// One order on every tab: what is measured at the left, the one action in the middle between its two companions,
/// the rest at the right.
void TestingPage::arrangeBars() {
    using namespace pageparts;
    QHash<QWidget *, QPushButton *> edit;
    for (auto *b : std::as_const(editButtons_)) edit.insert(b->parentWidget(), b);
    const auto bar = [&](Index index, QWidget *left, QWidget *centre, QWidget *right) {
        auto &pane = panes_[index];
        auto *layout = static_cast<QVBoxLayout *>(pane.widget->layout());
        QWidget *old = pane.bar;
        pane.bar = new ActionBar(left, centre, right);
        layout->addWidget(pane.bar);
        layout->removeWidget(old);
        pane.controls = nullptr;
        old->hide();
        old->deleteLater();
    };
    const auto editOf = [&](Index index) { return edit.value(panes_[index].bar); };
    int reading = 0;
    for (Index index : {PcieState, PciePower, PciePorts}) bar(index, nullptr, primary(linkReads_.at(reading++)), strip({editOf(index)}));
    linkA_->setProperty("pill", true);
    bar(PcieCompare, strip({linkStop_}), new Keys(linkA_, new QLabel(QStringLiteral("⇄")), linkB_), strip({editOf(PcieCompare)}));
    bar(PcieLatency, nullptr, primary(latency_), nullptr);
    bar(Nvme, strip({nvmeDrive_, nvmeRead_}), new Keys(nvmeLoadStop_, primary(nvmeLoadStart_), nvmeWatchButton_), strip({nvmePin_, editOf(Nvme)}));
    bar(Limits, strip({limitsLength_, limitsGpu_, limitsLoad_}), new Keys(limitsStop_, primary(limitsStart_), limitsRepeat_),
        strip({limitsSave_, limitsHistory_, editOf(Limits)}));
    bar(Wmi, strip({wmiAction_}), new Keys(wmiIdleButton_, primary(wmiActionButton_), wmiStop_), nullptr);
    bar(Sleep, strip({sleepCount_}), primary(sleepStart_), strip({sleepStop_}));
}

void TestingPage::balance(Index index) {
    if (!theme::experimentalEnabled()) return;
    QWidget *charts = index == Limits ? limitsCharts_ : nullptr;
    panes_[index].view->setVisible(!charts || charts->isHidden() || panes_[index].view->hasReport());
}

TestingPage::Pane &TestingPage::addTab(Index index, const QString &name, const QString &guide, QTabWidget *tabs) {
    if (!tabs) tabs = tabs_;
    auto &pane = panes_[index];
    pane.widget = new QWidget(tabs);
    pane.guide = guide;
    auto *layout = new QVBoxLayout(pane.widget);
    layout->setContentsMargins(8, 8, 8, 4);
    auto *about = note(guide, pane.widget);
    layout->addWidget(about);
    pane.controls = theme::experimentalEnabled() ? new pageparts::WrapRow : new QHBoxLayout;
    pane.controls->addStretch(1);
    if (!theme::experimentalEnabled()) layout->addLayout(pane.controls);
    pane.status = note(tr("Ready to capture."), pane.widget);
    layout->addWidget(pane.status);
    pane.view = new DiagReportView(pane.widget);
    pane.view->setCompact(true);
    layout->addWidget(pane.view, 1);
    if (theme::experimentalEnabled()) {
        // The controls stand in the bar under the report, as on every other page; the text keeps two lines on every tab.
        auto *bar = new QFrame(pane.widget);
        bar->setObjectName(QStringLiteral("actionBar"));
        bar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto *row = new QVBoxLayout(bar);
        row->setContentsMargins(18, 9, 18, 9);
        pane.controls->insertStretch(0, 1);
        row->addLayout(pane.controls);
        bar->setMinimumHeight(56);
        pane.bar = bar;
        about->setAlignment(Qt::AlignCenter);
        about->setMinimumHeight(2 * fontMetrics().lineSpacing() + 4);
        pane.status->setAlignment(Qt::AlignCenter);
        layout->addWidget(pane.status);
        layout->addWidget(bar);
        layout->setContentsMargins(0, theme::GAP_S, 0, 0);
    }
    tabs->addTab(pane.widget, name);
    return pane;
}

/// Experimental: the charts, the last reading and the watched runs each have a tab; status and buttons under them stay.
void TestingPage::splitNvme() {
    auto &pane = panes_[Nvme];
    auto *layout = static_cast<QVBoxLayout *>(pane.widget->layout());
    layout->itemAt(0)->widget()->hide();  // each tab says what it is for
    layout->setContentsMargins(0, 0, 0, 0);
    nvmeTabs_ = new QTabWidget(pane.widget);
    nvmeRunsView_ = new DiagReportView;
    nvmeRunsView_->setCompact(true);
    const auto add = [this](QWidget *content, const QString &name, const QString &guide) { addPart(nvmeTabs_, name, guide)->addWidget(content, 1); };
    add(nvmeCharts_, tr("Charts"), tr("The load test runs the same reads every time and shows temperature and speed as it goes. Watch temperatures starts no load: use it for your own workload."));
    add(pane.view, tr("Readings"), tr("Read once at idle and again after the same storage workload. Compare thermal headroom and new throttling transitions. If you adjust HCTM, repeat the workload with the new thresholds."));
    add(nvmeRunsView_, tr("Watched Runs"), tr("The runs of Watch temperatures, to compare HCTM or APST values over several of them."));
    nvmeCharts_->show();
    layout->insertWidget(0, nvmeTabs_, 1);
    nvmeTemperature_->setAccent(&theme::DANGER);
    nvmeSpeed_->setAccent(&theme::INFO);
    glyphs::tabs(nvmeTabs_, {"curve", "table", "history"});
}

/// Experimental: one observation on four tabs. Each view holds the whole report, so what is exported does not depend on the tab.
void TestingPage::splitLimits() {
    auto &pane = panes_[Limits];
    auto *layout = static_cast<QVBoxLayout *>(pane.widget->layout());
    layout->itemAt(0)->widget()->hide();  // each tab says what it is for
    layout->setContentsMargins(0, 0, 0, 0);
    limitsTabs_ = new QTabWidget(pane.widget);
    auto *summary = addPart(limitsTabs_, tr("Summary"), pane.guide);
    summary->addWidget(limitsCharts_, 1);
    summary->addWidget(pane.view, 2);
    pane.view->setPart(diag::ReportTab::Overview);
    pane.view->setMessage(tr("Start an observation to fill this page."));
    const auto add = [this](diag::ReportTab part, const QString &name, const QString &guide) {
        auto *view = new DiagReportView;
        view->setCompact(true);
        view->setPart(part);
        view->setMessage(tr("Start an observation to fill this page."));
        addPart(limitsTabs_, name, guide)->addWidget(view, 1);
        limitsViews_ << view;
    };
    add(diag::ReportTab::Limits, tr("Limits"), tr("Every change of a limit and what happened near it, the range of each limit, and who can set them."));
    add(diag::ReportTab::Course, tr("Timeline"), tr("What happened in which order, with the profile, power source and Scene at that time and the conditions at both ends."));
    add(diag::ReportTab::Measured, tr("Readings"), tr("Power and temperatures during the observation. With a marked load also the fans, the memory modules and the GPU's link."));
    layout->insertWidget(0, limitsTabs_, 1);
    glyphs::tabs(limitsTabs_, {"curve", "limit", "history", "table"});
}

/// A sub-tab with its guide over what it shows. The guide keeps two lines on every tab.
QVBoxLayout *TestingPage::addPart(QTabWidget *tabs, const QString &name, const QString &guide) {
    auto *page = new QWidget;
    auto *inside = new QVBoxLayout(page);
    inside->setContentsMargins(0, theme::GAP_S, 0, 0);
    auto *about = note(guide, page);
    about->setAlignment(Qt::AlignCenter);
    about->setMinimumHeight(2 * fontMetrics().lineSpacing() + 4);
    inside->addWidget(about);
    tabs->addTab(page, name);
    return inside;
}

/// Charts in equal columns above the report, hidden until there is something to show.
QWidget *TestingPage::addCharts(Pane &pane, const QList<QPair<LineChart **, QLabel *>> &charts) {
    auto *box = new QWidget(pane.widget);
    auto *grid = new QGridLayout(box);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(16);
    int column = 0;
    const bool studio = theme::experimentalEnabled();
    if (studio) grid->setHorizontalSpacing(theme::GAP_M);
    for (const auto &[chart, name] : charts) {
        *chart = new LineChart(box);
        (*chart)->setAccessibleName(name->text());
        if (studio) {  // each reading a card of its own, as tall as the page can give
            auto *card = new QFrame(box);
            card->setObjectName(QStringLiteral("healthCard"));
            auto *inside = new QVBoxLayout(card);
            inside->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
            name->setProperty("role", "cardTitle");
            name->setAlignment(Qt::AlignCenter);
            inside->addWidget(name);
            inside->addWidget(*chart, 1);
            (*chart)->setMinimumHeight(150);
            grid->addWidget(card, 0, column);
            grid->setColumnStretch(column++, 1);
            continue;
        }
        (*chart)->setFixedHeight(130);
        grid->addWidget(name, 0, column);
        grid->addWidget(*chart, 1, column);
        grid->setColumnStretch(column++, 1);
    }
    box->hide();
    auto *layout = qobject_cast<QVBoxLayout *>(pane.widget->layout());
    layout->insertWidget(layout->indexOf(pane.view), box, studio ? 1 : 0);
    if (studio) layout->setStretchFactor(pane.view, 2);
    return box;
}

void TestingPage::showReport(Index index, diag::Report report) {
    report.about = panes_[index].guide;
    report.limits.prepend(tr("Experimental evidence. Readings require confirmation before the feature is promoted."));
    panes_[index].view->setReport(report);
    if (index == Limits) for (auto *view : std::as_const(limitsViews_)) view->setReport(report);
    balance(index);
}

void TestingPage::setStatus(Index index, const QString &text) {
    panes_[index].status->setText(text);
    if (index != PcieState) return;
    for (Index other : {PciePower, PciePorts}) if (panes_[other].status) panes_[other].status->setText(text);
}

void TestingPage::showPcieState(const healthtesting::LinkRun &run) {
    auto links = healthtesting::pcieState(run);
    if (panes_[PciePower].widget) {
        const auto move = [&links](const QString &kind, const QString &code, const QString &title) {
            diag::Report out;
            out.code = code;
            out.title = title;
            for (qsizetype i = 0; i < links.tables.size();)
                if (links.tables.at(i).viewKind == kind) out.tables << links.tables.takeAt(i);
                else ++i;
            return out;
        };
        showReport(PciePower, move(QStringLiteral("pcie-power"), QStringLiteral("testing-pcie-power"), tr("PCIe Power State")));
        showReport(PciePorts, move(QStringLiteral("pcie-ports"), QStringLiteral("testing-pcie-ports"), tr("PCIe Ports")));
    }
    showReport(PcieState, links);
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
    QStringList lines{tr("An earlier session ended unexpectedly while Misc changes were in effect. The restart reset them."),
                      tr("Last change: %1").arg(changes_.crashed.first())};
    if (changes_.crashed.size() > 1) lines << tr("Also in effect: %1").arg(changes_.crashed.mid(1).join(QStringLiteral("; ")));
    notice_->setText(lines.join(QLatin1Char('\n')));
}

void TestingPage::readChanges() {
    changes_ = healthtesting::changeLog();
    presets_->refresh(changes_);
    restoreAll_->setToolTip(changes_.active.isEmpty() ? tr("The Misc tools have changed nothing that is still in effect.")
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
            notice_->setText(!result.ok() ? result.message() : tr("All original values are back."));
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
            readChanges();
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
    if (auto *faded = graphicsEffect()) faded->setEnabled(!unlocked);  // none with plain graphics
    setEnabled(unlocked);
    updateControls();
    setToolTip(unlocked ? QString() : tr("Unlock Centurion with your PIN to use the Misc tools."));
}

void TestingPage::updateControls() {
    const bool sampling = mode_ != Capture::Idle || samplingWorker_ || sleep_;
    const bool writable = enableWrites_->isChecked() && !restoring_ && !sampling && !nvmeBusy_ && !receiver_ && !presets_->operationActive();
    restoreAll_->setEnabled(!changes_.active.isEmpty() && !sampling && !restoring_ && !presets_->operationActive());
    for (auto *button : editButtons_) button->setEnabled(writable);
    presets_->setWritable(writable);
    for (auto *button : linkReads_) button->setEnabled(!sampling);
    linkA_->setEnabled(!sampling);
    linkB_->setEnabled(!sampling);
    latency_->setEnabled(!sampling);
    for (int i = 0; i < 2; ++i) linkLatency_[i]->setEnabled(!sampling && linkRuns_[i].captureOrder != 0);
    linkStop_->setEnabled(mode_ == Capture::LinkA || mode_ == Capture::LinkB || mode_ == Capture::LinkRegisters || mode_ == Capture::Experiment);
    limitsLength_->setEnabled(!watch_);
    limitsStart_->setEnabled(!watch_);
    limitsStop_->setEnabled(watch_);
    limitsGpu_->setEnabled(!watch_);
    limitsLoad_->setEnabled(watch_);
    limitsSave_->setEnabled(!watch_ && !limitsSetup_.isEmpty() && limitsSetup_ != limitsRecipe_);
    limitsRepeat_->setEnabled(!watch_ && !limitsRecipe_.isEmpty());
    nvmeRead_->setEnabled(!nvmeBusy_ && !sampling);
    nvmePin_->setEnabled(!nvmeNow_.isEmpty() && nvmeReadAt_ != nvmeReferenceAt_);
    nvmeWatchButton_->setText(nvmeWatch_ ? tr("Stop watching") : tr("Watch temperatures"));
    nvmeWatchButton_->setEnabled(nvmeWatch_ || (!sampling && !nvmeBusy_ && nvmeDrive_->count() > 0));
    nvmeDrive_->setEnabled(!sampling && !nvmeWatch_); // a load runs on the watched drive
    nvmeLoadStart_->setEnabled(!sampling && !nvmeBusy_ && nvmeDrive_->count() > 0);
    nvmeLoadStop_->setEnabled(mode_ == Capture::NvmeLoad);
    sleepCount_->setEnabled(!sleep_);
    sleepStart_->setEnabled(!operationActive());
    sleepStop_->setEnabled(sleep_);
    wmiIdleButton_->setEnabled(!receiver_ && !sleep_);
    wmiActionButton_->setEnabled(!receiver_ && !sleep_ && idleWindow_.complete);
    wmiStop_->setEnabled(receiver_);
    wmiAction_->setEnabled(!receiver_);
}

void TestingPage::openKnobs(const QString &section) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled()) return;
    if (!enableWrites_->isChecked() || mode_ != Capture::Idle || samplingWorker_ || nvmeBusy_ || receiver_ || presets_->operationActive()) return;
    auto *dialog = new TestingKnobDialog(section, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &QDialog::finished, this, &TestingPage::readChanges);
    connect(dialog, &TestingKnobDialog::compareRequested, this, &TestingPage::startExperiment);
    connect(enableWrites_, &QCheckBox::toggled, dialog, [dialog](bool unlocked) {
        if (!unlocked) dialog->revoke();
    });
    dialog->open();
}

bool TestingPage::operationActive() const {
    if (mode_ != Capture::Idle || samplingWorker_ || nvmeBusy_ || receiver_ || restoring_ || sleep_ || presets_->operationActive()) return true;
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
        panes_[PcieCompare].status->setText(tr("Battery sampling timed out."));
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
    panes_[PcieCompare].status->setText(tr("Measuring, %1 s. New battery readings: %2, at least %3 needed.")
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
    measuring_ = mode == Capture::LinkState ? PcieState : PcieCompare;
    setStatus(measuring_, tr("Reading PCIe settings and state…"));
    snapshotLink(mode != Capture::LinkState, [this, mode, seq, start](healthtesting::LinkRun run, auto capturedAt) {
        samplingWorker_ = false;
        if (seq == samplingGeneration_) {
            mode_ = Capture::Idle;
            if (mode == Capture::LinkState) {
                showPcieState(run);
                setStatus(PcieState, tr("PCIe state read complete."));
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
                showReport(PcieCompare, healthtesting::pcieComparison(linkRuns_[0], linkRuns_[1]));
                panes_[PcieCompare].status->setText(tr("Capture %1 complete. New battery readings: %2.")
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
    connect(open, &QPushButton::clicked, dialog, [dialog, numbers, problem, tooLong] {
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
        showReport(PcieCompare, healthtesting::pcieComparison(linkRuns_[0], linkRuns_[1]));
    });
    dialog->open();
}

void TestingPage::measureLatency() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || mode_ != Capture::Idle || samplingWorker_) return;
    mode_ = Capture::LinkRegisters;
    const auto seq = ++samplingGeneration_;
    samplingWorker_ = true;
    updateControls();
    measuring_ = PcieLatency;
    panes_[PcieLatency].status->setText(tr("Measuring drive latency. Leave the machine idle for about 30 seconds…"));
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "disk_latency"}}, this,
                    [this, seq](const privileged::Result &result) {
        samplingWorker_ = false;
        if (seq == samplingGeneration_) {
            mode_ = Capture::Idle;
            if (result.ok()) {
                const auto disks = result.json.value(QStringLiteral("disks")).toArray();
                showReport(PcieLatency, healthtesting::latencyReport(disks));
                healthtesting::attachLatency(nvmeRuns_, disks);
                saveObject(NvmeRuns, healthtesting::saveNvmeRuns(nvmeRuns_));
            }
            panes_[PcieLatency].status->setText(result.ok() ? tr("Drive latency read complete.") : result.message());
        }
        updateControls();
    }, 40000);
}

void TestingPage::showJournal() {
    bool readable = false;
    const auto runs = healthtesting::savedRuns(&readable);
    showReport(PcieJournal, healthtesting::runJournal(runs, readable));
    panes_[PcieJournal].status->setText(tr("Saved experiments: %1").arg(runs.size()));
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
    measuring_ = PcieCompare;
    pcieTabs_->setCurrentWidget(panes_[PcieCompare].widget);
    TestingExperiment::Readers readers;
    readers.power = [this](auto done) { readInBackground(this, [] { return healthtesting::powerSample(); }, std::move(done)); };
    readers.link = [this](auto done) { snapshotLink(false, [done](healthtesting::LinkRun run, auto) { done(std::move(run)); }); };
    experiment_ = new TestingExperiment(write, valueA, valueB, std::move(readers), {}, this);
    connect(experiment_, &TestingExperiment::progress, panes_[PcieCompare].status, &QLabel::setText);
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
            showReport(PcieCompare, std::move(report));
            panes_[PcieCompare].status->setText(tr("A/B experiment complete. A · %1 is active again.").arg(run.valueA)
                + (unsaved.isEmpty() ? QString() : QLatin1Char('\n') + tr("The run was not saved. %1").arg(unsaved)));
        } else panes_[PcieCompare].status->setText(tr("A/B experiment stopped. %1").arg(run.error));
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
    setStatus(measuring_, tr("Capture stopped. Previous results are available."));
    updateControls();
}

// Reads only and can take an hour: it goes on while another page is open or the PIN lock has closed.
void TestingPage::startWatch() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || watch_) return;
    const int minutes = limitsLength_->currentData().toInt();
    const auto run = ++watchRun_;
    limitSampler_ = std::make_shared<LimitSampler>();
    limitsLoad_->setCurrentIndex(0);
    watch_ = new LimitWatch([this, gpu = limitsGpu_->isChecked()](auto done) {
        readInBackground(this, [sampler = limitSampler_, gpu] { return sampler->sample(gpu); }, std::move(done));
    },
                            minutes * 60000, minutes <= 15 ? 2000 : 5000, this);
    watchChanges_ = 0;
    connect(watch_, &LimitWatch::sampled, this, [this, minutes] {
        const auto &log = watch_->log();
        panes_[Limits].status->setText(tr("Observing · %1 of %2 min · %3 samples · changes: %4")
            .arg(watch_->elapsedMs() / 60000).arg(minutes).arg(log.samples()).arg(log.changes()));
        showPower();
        if (std::exchange(watchChanges_, log.changes()) != log.changes()) showReport(Limits, log.report());
    });
    connect(watch_, &LimitWatch::finished, this, [this, run, minutes, gpu = limitsGpu_->isChecked()] {
        auto log = watch_->log();
        if (log.samples()) {
            const auto [profile, supply] = log.startConditions();
            limitsSetup_ = {{"minutes", minutes}, {"gpu", gpu}, {"profile", profile}, {"supply", supply}, {"device", healthtesting::testingDevice()}};
        }
        // Closing the driver session can take a moment; the last reference goes away on a worker.
        QThreadPool::globalInstance()->start([sampler = std::exchange(limitSampler_, nullptr)]() mutable { sampler.reset(); });
        if (log.samples()) showReport(Limits, log.report());
        // No closing comparison behind the PIN lock.
        if (log.samples() && unlock::Manager::instance().unlocked())
            readLimitSources([this, run, log](healthtesting::LimitLog::Sources sources) mutable {
                log.last = std::move(sources);
                if (run == watchRun_) showReport(Limits, log.report()); // not over a later observation
            });
        panes_[Limits].status->setText(tr("%1 · %2 samples").arg(log.ended).arg(log.samples()));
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

/// CPU and GPU power side by side. Without a GPU reading the CPU chart takes the whole width.
void TestingPage::showPower() {
    QVector<LineChart::Point> cpu, gpu, ctgp, driver;
    const auto &power = watch_->log().power();
    bool cutCpu = false, cutGpu = false, cutCtgp = false, cutDriver = false;
    for (const auto &point : power) {
        const double x = double(power.first().at.msecsTo(point.at)) / 1000;
        const auto label = QStringLiteral("%1 · %2").arg(point.at.toString(QStringLiteral("HH:mm:ss")), healthtesting::loadName(point.load));
        cutCpu |= point.gap || !point.cpu;
        cutGpu |= point.gap || !point.gpu;
        if (point.cpu) cpu.append({x, *point.cpu, label, std::exchange(cutCpu, false), point.readings});
        if (point.gpu) gpu.append({x, *point.gpu, label, std::exchange(cutGpu, false), point.readings});
        cutCtgp |= point.gap || !point.ctgp;
        cutDriver |= point.gap || !point.driver;
        if (point.ctgp) ctgp.append({x, *point.ctgp, label, std::exchange(cutCtgp, false)});
        if (point.driver) driver.append({x, *point.driver, label, std::exchange(cutDriver, false)});
    }
    limitsGpuPower_->setReferences({{ctgp, theme::WARN}, {driver, theme::PURPLE, Qt::DashLine}});
    QString name = tr("GPU power");
    const auto legend = [&name](const QVector<LineChart::Point> &line, const char *color, const QString &text) {
        if (!line.isEmpty()) name += QStringLiteral(" · <span style='color:%1'>%2</span>").arg(QLatin1String(color), text.toHtmlEscaped());
    };
    legend(ctgp, theme::WARN, tr("cTGP"));
    legend(driver, theme::PURPLE, tr("Driver limit (dashed)"));
    limitsGpuName_->setText(name);
    limitsCpu_->setPoints(cpu, QStringLiteral(" W"), QStringLiteral("watts"));
    limitsGpuPower_->setPoints(gpu, QStringLiteral(" W"), QStringLiteral("watts"));
    if (theme::experimentalEnabled()) limitsGpuPower_->parentWidget()->setVisible(!gpu.isEmpty());
    else {
        limitsGpuPower_->setVisible(!gpu.isEmpty());
        limitsGpuName_->setVisible(!gpu.isEmpty());
    }
    auto *grid = qobject_cast<QGridLayout *>(limitsCharts_->layout());
    grid->setColumnStretch(1, gpu.isEmpty() ? 0 : 1);
    grid->setHorizontalSpacing(gpu.isEmpty() ? 0 : theme::experimentalEnabled() ? theme::GAP_M : 16);
    limitsCharts_->setVisible(cpu.size() + gpu.size() > 1);
    balance(Limits);
}

void TestingPage::saveRecipe() {
    if (saveObject(LimitsRecipe, limitsSetup_)) {
        limitsRecipe_ = limitsSetup_;
        panes_[Limits].status->setText(tr("The setup of the last observation is saved."));
    } else panes_[Limits].status->setText(tr("The setup could not be saved."));
    updateControls();
}

/// Names what is different now. Only the user starts the observation, and nothing is set to match.
void TestingPage::repeatRecipe() {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || watch_) return;
    readInBackground(this, [] { return std::make_pair(healthtesting::powerSample(), healthtesting::testingDevice()); }, [this, epoch = lockEpoch_](auto now) {
        const int length = limitsLength_->findData(limitsRecipe_.value("minutes").toInt());
        if (epoch != lockEpoch_ || !isVisible() || watch_ || length < 0) return;
        const bool gpu = limitsRecipe_.value("gpu").toBool();
        const auto differences = healthtesting::recipeMismatches(limitsRecipe_, now.first, now.second);
        QMessageBox box(differences.isEmpty() ? QMessageBox::Question : QMessageBox::Warning, tr("Repeat Observation"),
                        tr("Saved setup: %1 min · live GPU readings %2 · profile %3 · power source %4")
                            .arg(QString::number(limitsRecipe_.value("minutes").toInt()), gpu ? tr("on") : tr("off"),
                                 limitsRecipe_.value("profile").toString(), limitsRecipe_.value("supply").toString())
                            + QStringLiteral("\n\n")
                            + (differences.isEmpty() ? tr("The conditions are the same now.")
                                                     : tr("Different now:\n%1\n\nThe results may not be comparable. Change this yourself first, or start anyway.").arg(differences.join(QLatin1Char('\n')))),
                        QMessageBox::Cancel, this);
        auto *start = box.addButton(tr("Start observation"), QMessageBox::AcceptRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() != start || epoch != lockEpoch_ || watch_) return;
        limitsLength_->setCurrentIndex(length);
        limitsGpu_->setChecked(gpu);
        startWatch();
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
    std::exchange(sleep_, nullptr)->deleteLater();
    updateControls();
}

void TestingPage::readDrives() {
    if (load_ || nvmeWatch_) return;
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
            nvmeReport_ = healthtesting::nvmeLoad(loads_);
            showNvme();
        }
        else if (nvmeWatchBesideLoad_ && nvmeWatch_) { // no load, nothing to watch
            nvmeWatchTimer_->stop();
            ++nvmeWatchGeneration_;
            nvmeWatch_.reset();
        }
        const auto error = run.value("error").toString();
        panes_[Nvme].status->setText(!error.isEmpty() ? error
            : run.value("samples").toArray().isEmpty() ? tr("The drive is already at its temperature limit or reports no temperature. No load was started.")
            : nvmeWatch_ && nvmeWatchBesideLoad_ ? tr("Load test ended. The temperature is watched until the drive has cooled down.")
                                                      : tr("Load test ended. Let the drive cool down before the next one."));
        updateControls();
    });
    if (!nvmeWatch_) startNvmeWatch(true);
    if (nvmeTabs_) nvmeTabs_->setCurrentIndex(0);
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
    showNvmeCharts(temperature, speed, tr("Read speed"), run.value("limit_c").toDouble());
    panes_[Nvme].status->setText(tr("Reading from %1 · %2 of %3 s · %4 °C, stops at %5 °C").arg(run.value("name").toString())
        .arg(temperature.last().x, 0, 'f', 0).arg(run.value("seconds").toInt()).arg(temperature.last().y, 0, 'f', 0).arg(run.value("limit_c").toDouble(), 0, 'f', 0));
}

/// `limit` in °C, 0 when the drive names none. Experimental: the title carries the readings, and the limit is a line, so
/// the room left below it can be seen.
void TestingPage::showNvmeCharts(const QVector<LineChart::Point> &temperature, const QVector<LineChart::Point> &speed, const QString &speedName, double limit) {
    const bool studio = theme::experimentalEnabled();
    const bool limited = studio && limit > 0 && temperature.size() > 1;
    if (limited)
        nvmeTemperature_->setReferences({{{{temperature.first().x, limit, {}}, {temperature.last().x, limit, {}}}, theme::WARN, Qt::DashLine}});
    else nvmeTemperature_->setReferences({});
    nvmeTemperature_->setPoints(temperature, QStringLiteral(" °C"), QStringLiteral("celsius"));
    nvmeSpeed_->setPoints(speed, QStringLiteral(" MB/s"), QStringLiteral("mb_per_s"));
    nvmeSpeed_->setAccessibleName(speedName);
    QString heat = tr("Temperature"), rate = speedName;
    if (studio) {
        const auto less = [](const LineChart::Point &a, const LineChart::Point &b) { return a.y < b.y; };
        const auto part = [](const char *color, const QString &text) {
            return QStringLiteral(" · <span style='color:%1'>%2</span>").arg(QLatin1String(color), text.toHtmlEscaped());
        };
        if (!temperature.isEmpty())
            heat += part(theme::DANGER, tr("%1 °C").arg(temperature.last().y, 0, 'f', 0))
                + part(theme::MUTED, tr("highest %1 °C").arg(std::max_element(temperature.cbegin(), temperature.cend(), less)->y, 0, 'f', 0));
        if (limited) heat += part(theme::WARN, tr("limit %1 °C (dashed)").arg(limit, 0, 'f', 0));
        if (!speed.isEmpty())
            rate += part(theme::INFO, tr("%1 MB/s").arg(speed.last().y, 0, 'f', 0))
                + part(theme::MUTED, tr("lowest %1 MB/s").arg(std::min_element(speed.cbegin(), speed.cend(), less)->y, 0, 'f', 0));
    }
    nvmeTemperatureName_->setText(heat);
    nvmeSpeedName_->setText(rate);
    nvmeCharts_->show();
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
            nvmeReport_ = healthtesting::nvmeThermal(nvmeReference_, result.json);
            showNvme();
            if (nvmeTabs_) nvmeTabs_->setCurrentIndex(1);
            nvmeNow_ = result.json;
            nvmeReadAt_ = QDateTime::currentDateTime();
            if (nvmeReference_.isEmpty()) {
                nvmeReference_ = nvmeNow_;
                nvmeReferenceAt_ = nvmeReadAt_;
                panes_[Nvme].status->setText(tr("Read complete. This is the reference for the next readings."));
            } else panes_[Nvme].status->setText(tr("Read complete. Compared with the reading of %1.").arg(nvmeReferenceAt_.toString(QStringLiteral("HH:mm:ss"))));
        } else panes_[Nvme].status->setText(result.message());
        updateControls();
    }, 110000);
}

void TestingPage::showNvme() {
    if (nvmeTabs_) {
        if (!nvmeReport_.code.isEmpty()) showReport(Nvme, nvmeReport_);
        diag::Report runs;
        runs.code = QStringLiteral("testing-nvme-runs");
        runs.title = tr("NVMe Temperature Watch");
        healthtesting::nvmeCurve(nvmeLastWatch_, runs);
        healthtesting::nvmeSettings(nvmeRuns_, runs);
        if (!runs.findings.isEmpty() || !runs.tables.isEmpty()) nvmeRunsView_->setReport(runs);
        return;
    }
    auto report = nvmeReport_;
    if (report.code.isEmpty()) {
        report.code = QStringLiteral("testing-nvme");
        report.title = tr("NVMe Temperature Watch");
    }
    healthtesting::nvmeCurve(nvmeLastWatch_, report);
    healthtesting::nvmeSettings(nvmeRuns_, report);
    showReport(Nvme, report);
}

/// Reads only and starts no load, so it goes on while another page is open or the PIN lock has closed. Beside a load test it
/// ends once the drive has cooled down. The SMART counters are read at the ends of a watch the user started.
void TestingPage::startNvmeWatch(bool besideLoad) {
    if (!unlock::Manager::instance().unlocked() || !isEnabled() || nvmeWatch_ || nvmeDrive_->count() == 0) return;
    nvmeWatch_.emplace();
    nvmeWatch_->name = nvmeDrive_->currentData().toString();
    nvmeWatch_->apstBefore = healthtesting::nvmeTolerance(nvmeWatch_->name);
    nvmeWatchBesideLoad_ = besideLoad;
    if (nvmeTabs_) nvmeTabs_->setCurrentIndex(0);
    const auto generation = ++nvmeWatchGeneration_;
    if (!besideLoad) {
        panes_[Nvme].status->setText(tr("Watching the temperatures…"));
        privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "nvme_thermal"}}, this,
                        [this, generation](const privileged::Result &result) {
            if (generation == nvmeWatchGeneration_ && nvmeWatch_ && result.ok()) nvmeWatch_->before = result.json;
        }, 110000);
    }
    nvmeSampling_ = false;
    nvmeWatchTimer_->start();
    sampleNvme();
    updateControls();
}

void TestingPage::sampleNvme() {
    if (nvmeSampling_ || !nvmeWatch_) return;
    nvmeSampling_ = true;
    readInBackground(this, [name = nvmeWatch_->name, first = nvmeWatch_->samples.isEmpty()] {
        auto sample = healthtesting::nvmeSample(name);
        sample.at = QDateTime::currentDateTime();
        sample.suspendNs = sysinfo::suspendOffsetNs();
        return std::make_pair(sample, first ? healthtesting::nvmeLimits(name) : QMap<QString, double>{});
    }, [this, generation = nvmeWatchGeneration_](auto read) {
        if (generation != nvmeWatchGeneration_ || !nvmeWatch_) return;
        nvmeSampling_ = false;
        auto &run = *nvmeWatch_;
        if (run.samples.isEmpty()) run.limits = read.second;
        run.samples << read.first;
        const auto begin = run.samples.first().at;
        if (!load_) { // its own chart has a reading every second
            QVector<LineChart::Point> temperature, speed;
            for (qsizetype i = 0; i < run.samples.size(); ++i) {
                const auto &sample = run.samples.at(i);
                const double x = double(begin.msecsTo(sample.at)) / 1000;
                const auto label = sample.at.toString(QStringLiteral("HH:mm:ss"));
                const bool gap = healthtesting::nvmeGap(run, i);
                if (sample.temps.contains(QStringLiteral("Composite"))) temperature.append({x, sample.temps.value(QStringLiteral("Composite")), label, gap});
                if (i == 0 || !sample.readMb || !run.samples.at(i - 1).readMb) continue;
                const auto &old = run.samples.at(i - 1);
                const double moved = *sample.readMb + *sample.writtenMb - *old.readMb - *old.writtenMb;
                if (moved >= 0) speed.append({x, moved * 1000 / double(std::max<qint64>(1, old.at.msecsTo(sample.at))), label, gap});
            }
            showNvmeCharts(temperature, speed, tr("Reads and writes"), run.limits.value(QStringLiteral("Composite")));
            if (!nvmeBusy_)
                panes_[Nvme].status->setText(run.samples.last().temps.isEmpty() ? tr("Watching %1 · no temperature could be read").arg(run.name)
                    : tr("Watching %1 · %2 min · %3").arg(run.name).arg(begin.secsTo(run.samples.last().at) / 60).arg(healthtesting::nvmeComposite(run.samples.last())));
        }
        if (begin.secsTo(run.samples.last().at) >= 3600 || (nvmeWatchBesideLoad_ && !load_ && healthtesting::nvmeCooled(run))) endNvmeWatch();
    });
}

void TestingPage::endNvmeWatch() {
    if (!nvmeWatch_) return;
    nvmeWatchTimer_->stop();
    ++nvmeWatchGeneration_;
    auto run = std::move(*nvmeWatch_);
    nvmeWatch_.reset();
    run.apstAfter = healthtesting::nvmeTolerance(run.name);
    const auto finish = [this, saved = !nvmeWatchBesideLoad_](healthtesting::NvmeRun run) {
        nvmeLastWatch_ = run;
        if (saved && !run.samples.isEmpty()) {
            if (nvmeRuns_.size() == healthtesting::MaxNvmeRuns) nvmeRuns_.removeFirst();
            nvmeRuns_.append(run);
            saveObject(NvmeRuns, healthtesting::saveNvmeRuns(nvmeRuns_));
        }
        if (!load_) {
            showNvme();
            panes_[Nvme].status->setText(tr("Temperature watch ended · %1 readings").arg(run.samples.size()));
        }
        updateControls();
    };
    // No closing SMART reading behind the PIN lock.
    if (nvmeWatchBesideLoad_ || !unlock::Manager::instance().unlocked()) { finish(std::move(run)); return; }
    nvmeBusy_ = true;
    panes_[Nvme].status->setText(tr("Reading the drive's counters…"));
    updateControls();
    privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", "nvme_thermal"}}, this,
                    [this, run, finish](const privileged::Result &result) mutable {
        nvmeBusy_ = false;
        if (result.ok()) run.after = result.json;
        finish(std::move(run));
    }, 110000);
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
    if (!idle) currentWindow_.action = wmiAction_->currentText();
    connect(receiver_, &AcpiEvents::captureGap, this, [this] { if (wmiTimer_->isActive()) ++currentWindow_.gaps; });
    connect(receiver_, &AcpiEvents::notification, this, [this](const QString &cls, const QString &id, uint type, uint, uint) {
        if (!wmiTimer_->isActive() || !healthtesting::wmiNotification(cls, id)) return;
        currentWindow_.add(wmiClock_.elapsed(), {cls, id, type});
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
        beginWmiWindow();
    });
    panes_[Wmi].status->setText(tr("Preparing the capture…"));
    updateControls();
    hotkeys_->start(privileged::pkexecPath(), QStringLiteral("health-reader"), {{"op", "hotkeys"}});
}

/// The window opens with the first reading of the states it watches.
void TestingPage::beginWmiWindow() {
    if (wmiTimer_->isActive() || wmiReading_) return;
    wmiReading_ = true;
    readWmiState([this] {
        wmiClock_.start();
        wmiTimer_->start(WmiWindowMs);
        panes_[Wmi].status->setText(capturingIdle_ ? tr("Keep the machine quiet for five seconds.")
                                                 : tr("Trigger %1 once in the next five seconds.").arg(wmiAction_->currentText()));
    });
}

/// Reads the states again and again until the window ends. `opened` runs once, after the first reading.
void TestingPage::readWmiState(std::function<void()> opened) {
    readInBackground(this, [start = std::chrono::steady_clock::now()] {
        healthtesting::WmiState state;
        const auto ms = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count(); };
        state.from = ms();
        state.power = healthtesting::powerSample();
        state.backlight = healthtesting::keyboardBacklight();
        state.to = ms();
        return state;
    }, [this, opened = std::move(opened), generation = wmiGeneration_, asked = wmiTimer_->isActive() ? wmiClock_.elapsed() : 0](healthtesting::WmiState state) {
        if (generation != wmiGeneration_ || !receiver_) return;
        if (opened) {
            opened();
            state.from = state.to = 0; // before the window
        } else {
            state.from += asked;
            state.to += asked;
        }
        currentWindow_.states << state;
        QTimer::singleShot(200, this, [this, generation] { if (generation == wmiGeneration_ && wmiTimer_->isActive()) readWmiState({}); });
    });
}

void TestingPage::stopWmi(bool complete) {
    if (!receiver_) return;
    wmiTimer_->stop();
    ++wmiGeneration_;
    wmiReading_ = false;
    delete std::exchange(receiver_, nullptr);
    delete std::exchange(hotkeys_, nullptr);
    if (complete) {
        currentWindow_.complete = true;
        currentWindow_.elapsedMs = wmiClock_.elapsed();
        currentWindow_.states << healthtesting::WmiState{currentWindow_.elapsedMs, 0, healthtesting::powerSample(), healthtesting::keyboardBacklight()};
        currentWindow_.states.last().to = wmiClock_.elapsed();
        if (capturingIdle_) {
            idleWindow_ = std::move(currentWindow_);
            actionWindows_.clear();
        } else {
            const auto same = [&](const healthtesting::WmiWindow &window) { return window.action == currentWindow_.action; };
            if (std::count_if(actionWindows_.cbegin(), actionWindows_.cend(), same) == 6) // six of each action
                actionWindows_.erase(std::find_if(actionWindows_.cbegin(), actionWindows_.cend(), same));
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
