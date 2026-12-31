#include "operationevents.h"
#include "diagsources.h"
#include "glyphs.h"
#include "gpustressbox.h"
#include "consolelog.h"

#include "curvepage.h"
#include "curvehistory.h"
#include "curvevalues.h"
#include "nvml.h"
#include "testcard.h"
#include "theme.h"

#include <QComboBox>
#include <QDateTime>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QGroupBox>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSpinBox>
#include <QThread>
#include <QStandardPaths>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <climits>
#include <memory>

namespace {

constexpr int STUCK_GRACE_S = 120;  // the tool ends itself; one still running this long after is killed
constexpr int SETTLE_MS = 3000;     // kernel events reach onFault ~1.5 s after they are logged (HealthTab debounce): wait for them

// tr()'s plural count is an int; a broken VRAM run can have more wrong words than that.
int plural(qint64 n) { return int(qMin<qint64>(n, INT_MAX)); }

QString findTool(const QString &name) {
    QString p = QStandardPaths::findExecutable(name);
    if (p.isEmpty()) p = QStandardPaths::findExecutable(name, {QStringLiteral("/usr/local/bin"), QStringLiteral("/usr/bin")});
    return p;
}

} // namespace

/// Reads the GPU under test once a second. NVML can block for a while, so it never runs in the window's thread. The
/// test keeps the GPU awake anyway: holding NVML open meanwhile costs nothing.
class GpuLoadMeter final : public QObject {
    Q_OBJECT
public:
    explicit GpuLoadMeter(const QByteArray &pci, int vendor) : pci_(pci), vendor_(vendor) { clock_.start(); }
    void read() {
        if (vendor_ == gpustress::AMD || vendor_ == gpustress::INTEL) {
            Q_EMIT measured(sysfs_.read(QStringLiteral("/sys"), QString::fromLatin1(pci_), vendor_, clock_.elapsed()));
            return;
        }
        if (!tried_) { tried_ = true; if (vendor_ == gpustress::NVIDIA) nvml_.reset(Nvml::open(pci_)); }
        gpustress::Load one;
        if (nvml_) {
            const auto reasons = nvml_->eventReasons();
            const auto usage = nvml_->usage();
            one.add(usage ? std::optional<unsigned>(usage->gpu) : std::nullopt,
                    nvml_->clock(0).value_or(0), nvml_->powerMw(), nvml_->temp(),
                    reasons ? std::optional<bool>((*reasons & 0x04) != 0) : std::nullopt, nvml_->clock(2));
        } else {
            one.add(std::nullopt, 0, std::nullopt, std::nullopt, std::nullopt);
        }
        Q_EMIT measured(one);
    }
Q_SIGNALS:
    void measured(const gpustress::Load &one);
private:
    const QByteArray pci_;
    int vendor_;
    gpustress::SysfsMeter sysfs_;
    QElapsedTimer clock_;
    std::unique_ptr<Nvml> nvml_;
    bool tried_ = false;
};

GpuStressBox::GpuStressBox(QWidget *parent) : QWidget(parent) {
    // A titled frame of its own: each test is a separate run, not part of the one above.
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *frame = new QGroupBox(tr("GPU Test"));
    glyphs::title(frame, "gpu");
    const bool card = theme::experimentalEnabled();  // one of three equal cards (testcard.h)
    frame->setObjectName(card ? QStringLiteral("box_grey") : QStringLiteral("box_green"));
    outer->addWidget(frame);
    auto *root = new QVBoxLayout(frame);

    program_ = findTool(QStringLiteral("centurion-gpustress"));
    if (program_.isEmpty()) {
        auto *hint = new QLabel(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::MUTED,
            tr("Checks a GPU curve or memory offset with Vulkan compute work. Needs centurion-gpustress, which is "
               "installed next to centurion-cooltest.").toHtmlEscaped()));
        hint->setWordWrap(true);
        root->addWidget(hint);
        return;
    }

    auto *intro = new QLabel(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::MUTED,
        tr("Loads the GPU with Vulkan compute work whose correct result is known and counts every wrong result, "
           "and watches for GPU errors in the kernel log meanwhile. Run the VRAM test after changing a memory "
           "clock offset and the Core test after changing a core curve (undervolt / overclock). The screen may "
           "stutter while it runs, and an unstable curve can freeze the machine: save your work first. A pass is evidence, "
           "not proof. Each result is kept with the GPU curve in effect.")
            .toHtmlEscaped()));
    intro->setWordWrap(true);
    root->addWidget(intro);
    if (card) testcard::head(root, QStringLiteral("dgpu"), intro,
                             tr("VRAM: after a memory clock change. Core: after a curve change. Save your work first: an unstable curve can freeze the machine."));
    klogNote_ = new QLabel(QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::MUTED,
        tr("The kernel log is not readable without a password here, so GPU errors are not counted during the test; "
           "only the test's own results are.").toHtmlEscaped()));
    klogNote_->setWordWrap(true);
    klogNote_->setVisible(!kernelLive_);
    root->addWidget(klogNote_);

    auto *row = new QHBoxLayout;
    row->addWidget(new QLabel(tr("GPU")));
    device_ = new QComboBox;
    row->addWidget(device_, 1);
    if (card) {
        device_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        device_->setMinimumContentsLength(12);
        row->addWidget(new QLabel(tr("Test")));
    }
    mode_ = new QComboBox;
    mode_->addItem(tr("VRAM"), static_cast<int>(gpustress::Mode::Vram));
    mode_->addItem(tr("Core"), static_cast<int>(gpustress::Mode::Core));
    row->addWidget(mode_);
    percentLabel_ = new QLabel(tr("VRAM to Test"));
    row->addWidget(percentLabel_);
    percent_ = new QSpinBox;
    percent_->setRange(gpustress::MIN_PERCENT, gpustress::MAX_PERCENT);
    percent_->setSingleStep(5);
    percent_->setValue(gpustress::DEFAULT_PERCENT);
    percent_->setSuffix(QStringLiteral(" %"));
    row->addWidget(percent_);
    row->addWidget(new QLabel(tr("Duration")));
    minutes_ = new QComboBox;
    for (int m : {1, 5, 10, 15, 30, 60}) minutes_->addItem(tr("%n min", nullptr, m), m);
    minutes_->setCurrentIndex(minutes_->findData(gpustress::DEFAULT_MINUTES));
    row->addWidget(minutes_);
    run_ = new QPushButton(tr("Start"));
    run_->setEnabled(false);  // until a GPU is listed
    connect(run_, &QPushButton::clicked, this, [this] {
        if (devices_.isEmpty()) { Q_EMIT probeRequested(); return; }  // "Find GPUs"
        if (!proc_) { start(); return; }
        cancelled_ = true;
        proc_->terminate();  // the tool stops at its next submission and prints "stopped"
    });
    row->addWidget(run_);
    root->addLayout(row);
    profileRow_ = new QWidget;
    auto *profiles = new QHBoxLayout(profileRow_);
    profiles->setContentsMargins(0, 0, 0, 0);
    profiles->addWidget(new QLabel(tr("Core load")));
    profile_ = new QComboBox;
    profile_->addItem(tr("Mix (default)"), QStringLiteral("mix"));
    profile_->addItem(QStringLiteral("Classic"), QStringLiteral("classic"));
    profile_->addItem(QStringLiteral("Exact"), QStringLiteral("exact"));
    profile_->addItem(QStringLiteral("Droop"), QStringLiteral("droop"));
    profile_->addItem(QStringLiteral("Step"), QStringLiteral("step"));
    profile_->addItem(tr("Cache and shared memory"), QStringLiteral("cache"));
    profile_->addItem(tr("Branch and control flow"), QStringLiteral("branch"));
    for (const auto &name : {"power-1", "power-2", "power-4", "power-mem64", "power-mem256",
                            "droop-fma-control", "droop-fma-barrier", "droop-fma"})
        profile_->addItem(QString::fromLatin1(name), QString::fromLatin1(name));
    profile_->setToolTip(tr("Power and Droop-FMA are experimental single-load profiles. Their results do not validate the entire mix."));
    profiles->addWidget(profile_, 1);
    auto *comparePower = new QPushButton(tr("Compare power runs"));
    profiles->addWidget(comparePower);
    connect(comparePower, &QPushButton::clicked, this, [this] {
        if (proc_) return;
        if (QMessageBox::question(this,tr("Compare power runs"),
            tr("Confirm that the recent power profiles were measured under the same AC, power profile, cooling and background load conditions. No GPU settings will be changed.")) != QMessageBox::Yes) return;
        const auto winner=gpustress::powerWinner(gpustress::load(),device_->currentData().toString());
        QMessageBox::information(this,tr("Compare power runs"),winner
            ? tr("Highest repeatable measured power: %1. This is not a stability verdict.").arg(*winner)
            : tr("No clear winner. Two valid comparable runs of each power profile are required."));
    });
    root->addWidget(profileRow_);
    profileRow_->hide();
    vramProfileRow_ = new QWidget;
    auto *vramProfiles = new QHBoxLayout(vramProfileRow_);
    vramProfiles->setContentsMargins(0,0,0,0);
    vramProfiles->addWidget(new QLabel(tr("VRAM load")));
    vramProfile_ = new QComboBox;
    vramProfile_->addItem(tr("Patterns (default)"), QStringLiteral("patterns"));
    vramProfile_->addItem(tr("Verify and invert"), QStringLiteral("invert"));
    vramProfile_->addItem(tr("Combined · Power"), QStringLiteral("combo-power"));
    vramProfile_->addItem(tr("Combined · Droop-FMA"), QStringLiteral("combo-droop"));
    vramProfile_->addItem(tr("Scattered addresses"), QStringLiteral("scattered"));
    vramProfile_->addItem(tr("Retention · heated (30 s hold)"), QStringLiteral("retention"));
    vramProfile_->setToolTip(tr("Combined profiles reserve memory for compute and interleave checked GPU work with VRAM passes. They may allocate less VRAM."));
    vramProfiles->addWidget(vramProfile_,1);
    root->addWidget(vramProfileRow_);

    connect(mode_, &QComboBox::currentIndexChanged, this, [this] {
        const bool vram = mode_->currentData().toInt() == static_cast<int>(gpustress::Mode::Vram);
        percentLabel_->setVisible(vram);
        percent_->setVisible(vram);
        profileRow_->setVisible(!vram);
        vramProfileRow_->setVisible(vram);
    });

    status_ = new QLabel;
    status_->setWordWrap(true);
    status_->setVisible(false);
    root->addWidget(status_);

    results_ = new QTreeWidget;
    results_->setRootIsDecorated(false);
    results_->setHeaderLabels({tr("Date"), tr("Test"), tr("GPU"), tr("Size"), tr("Duration"), tr("Passes"), tr("Errors"), tr("Result"), tr("GPU Curve")});
    results_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    results_->setMaximumHeight(160);
    root->addWidget(results_);
    if (card) testcard::form(root, row, status_);

    ticker_ = new QTimer(this);  // only while a test runs
    ticker_->setInterval(1000);
    connect(ticker_, &QTimer::timeout, this, &GpuStressBox::tick);

    // A run of an earlier session that never ended: the machine went down under it (or Centurion did).
    const QJsonArray crashed = gpustress::settle(diagsrc::bootId());
    if (!crashed.isEmpty()) {
        const QJsonObject c = crashed.last().toObject();
        const QString curve = curvevalues::label(c.value(QStringLiteral("curve")).toString(), c.value(QStringLiteral("curve_fp")).toString());
        const QString msg = curve.isEmpty() ? tr("The machine went down during the GPU test.")
            : tr("The machine went down during the GPU test (GPU curve: %1). Use a higher voltage before trusting it.").arg(curve);
        note(msg, theme::DANGER);
        crashNote_ = true;
        QTimer::singleShot(0, this, [this, msg] { Q_EMIT alert(tr("GPU test: the machine went down"), msg); });
    }
    fill();
}

// Child processes outlive the widgets their slots use: ~QProcess waits for a running
// process and emits finished() into them. Cut the slots first, as CoolingPage does.
GpuStressBox::~GpuStressBox() {
    // An orderly exit during a run: the "running" record would read as a crash of the machine at the next boot.
    if (proc_) gpustress::store(record(QStringLiteral("incomplete"), elapsed_.elapsed() / 1000));
    stopMeter();
    for (auto *p : findChildren<QProcess *>(Qt::FindDirectChildrenOnly)) { p->disconnect(this); p->kill(); p->waitForFinished(2000); }
}

void GpuStressBox::note(const QString &text, const char *color) {
    status_->setVisible(true);
    status_->setText(QStringLiteral("<span style='color:%1'>%2</span>").arg(QLatin1String(color), text.toHtmlEscaped()));
}

void GpuStressBox::setIdle(bool idle) {
    device_->setEnabled(idle);
    mode_->setEnabled(idle);
    profile_->setEnabled(idle);
    vramProfile_->setEnabled(idle);
    percent_->setEnabled(idle);
    minutes_->setEnabled(idle);
}

void GpuStressBox::refresh(bool blocked, bool asleep) {
    if (!run_ || proc_) return;  // no tool, or a test is running
    if (blocked) {
        blocked_ = true;
        run_->setEnabled(false);
        note(tr("The NVIDIA GPU is off or not initialised, so it is not probed (listing its Vulkan device could wake "
                "it or hang). Switch it on and open this page again."), theme::WARN);
        return;
    }
    if (blocked_) { blocked_ = false; crashNote_ = false; status_->setVisible(false); run_->setEnabled(!devices_.isEmpty()); }
    if (asleep && devices_.isEmpty() && !listProc_) {
        note(tr("The GPU is asleep. Listing the GPUs wakes it."), theme::MUTED);
        run_->setText(tr("Find GPUs"));
        run_->setEnabled(true);
        return;
    }
    // Listing initialises the Vulkan drivers, so it happens when the page is shown, never at start-up.
    if (devices_.isEmpty() && !listProc_) loadDevices();
}

void GpuStressBox::loadDevices() {
    run_->setEnabled(false);
    listProc_ = new QProcess(this);
    consolelog::watch(listProc_);
    listProc_->setStandardErrorFile(QProcess::nullDevice());
    auto done = [this] {
        if (!listProc_) return;
        devices_ = gpustress::parseDevices(listProc_->readAllStandardOutput());
        listProc_->deleteLater();
        listProc_ = nullptr;
        showDevices();
    };
    connect(listProc_, &QProcess::finished, this, done);
    connect(listProc_, &QProcess::errorOccurred, this, [done](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) done(); });
    listProc_->start(program_, {QStringLiteral("list")});
}

void GpuStressBox::showDevices() {
    device_->clear();
    for (const gpustress::Device &d : std::as_const(devices_))
        device_->addItem(QStringLiteral("%1 (%2)").arg(d.name, d.pci), d.pci);
    device_->setCurrentIndex(gpustress::preselect(devices_));
    run_->setText(tr("Start"));
    run_->setEnabled(!devices_.isEmpty() && !proc_);
    if (devices_.isEmpty())
        note(tr("No Vulkan GPU found. The test needs a Vulkan driver (Mesa, or the NVIDIA driver's Vulkan support)."), theme::WARN);
    else if (!proc_ && !crashNote_)  // what brought the machine down stays until the next test
        status_->setVisible(false);
}

void GpuStressBox::setKernelLog(bool live) {
    kernelLive_ = live;
    if (proc_ && !live) kernelObserved_ = false;
    if (klogNote_) klogNote_->setVisible(!live);
}

void GpuStressBox::onFault(const QJsonObject &e) {
    if (proc_ && gpustress::faultOf(e, vendorId_, pci_)) ++faults_;
}

void GpuStressBox::chooseCore() {
    if (mode_ && !proc_) {
        profile_->setCurrentIndex(0);
        mode_->setCurrentIndex(mode_->findData(static_cast<int>(gpustress::Mode::Core)));
    }
}

void GpuStressBox::stopMeter() {
    if (!meterThread_) return;
    meter_->disconnect(this);
    // The thread ends by itself after the reading in progress; the window does not wait for the driver.
    meterThread_->quit();
    meterThread_ = nullptr;
    meter_ = nullptr;
}

void GpuStressBox::start() {
    const auto m = static_cast<gpustress::Mode>(mode_->currentData().toInt());
    const int seconds = minutes_->currentData().toInt() * 60;
    const gpustress::Plan p = gpustress::plan(m, device_->currentData().toString(), percent_->value(), seconds, (m == gpustress::Mode::Vram ? vramProfile_ : profile_)->currentData().toString());
    if (!p.error.isEmpty()) {
        note(p.error == QLatin1String("device") ? tr("Choose a GPU to test.") : tr("The test settings are not valid."), theme::WARN);
        return;
    }
    launch(p, m, seconds);
}

void GpuStressBox::launch(const gpustress::Plan &p, gpustress::Mode m, int seconds) {
    runMode_ = m;
    seconds_ = seconds;
    pci_ = device_->currentData().toString();
    vendorId_ = 0;
    for (const gpustress::Device &d : std::as_const(devices_))
        if (d.pci == pci_) vendorId_ = d.vendorId;
    deviceName_ = device_->currentText();
    // What the result is about: the curve in effect at the start. The journal's GPU curve is the NVIDIA card's;
    // a test of another GPU names none.
    const bool curveCard = vendorId_ == gpustress::NVIDIA;
    curve_ = curveCard ? CurvePage::currentState(QStringLiteral("gpu")) : QString();
    curveJournal_ = curvehistory::gpuJournalToken({}, &curveJournalVerified_);
    curveRecord_ = curveCard ? CurvePage::currentCurve(QStringLiteral("gpu")) : QJsonObject();
    bool complete = false;
    curveChanged_ = !curveJournal_ || curveJournal_ != curvehistory::gpuJournalToken({}, &complete);
    curveJournalVerified_ = curveJournalVerified_ && complete;
    run_state_ = {};
    partial_.clear();
    faults_ = 0;
    kernelObserved_ = kernelLive_;
    cancelled_ = false;
    crashNote_ = false;
    load_ = {};
    meterPending_ = false;
    lastMeterSecond_ = activeSinceMs_ = meterRequestedMs_ = -1;
    ++meterGeneration_;
    id_ = QDateTime::currentSecsSinceEpoch();
    qRegisterMetaType<gpustress::Load>();
    meterThread_ = new QThread;
    meter_ = new GpuLoadMeter(pci_.toLatin1(), vendorId_);
    meter_->moveToThread(meterThread_);
    connect(meterThread_, &QThread::finished, meter_, &QObject::deleteLater);
    connect(meterThread_, &QThread::finished, meterThread_, &QObject::deleteLater);
    connect(meter_, &GpuLoadMeter::measured, this, [this, generation = meterGeneration_](const gpustress::Load &one) {
        if (meterGeneration_ != generation || !meter_) return;
        meterPending_ = false;
        if (run_state_.active && !settling_ && activeSinceMs_ >= 0 && meterRequestedMs_ >= activeSinceMs_) {
            auto sample = one;
            sample.intervals = 0; // counted when the sample was scheduled
            load_.merge(sample);
        }
    });
    meterThread_->start(QThread::LowPriority);
    proc_ = new QProcess(this);
    consolelog::watch(proc_);
    operations::notifyChanged();
    proc_->setStandardErrorFile(QProcess::nullDevice());  // diagnostics only; the verdict is on stdout
    connect(proc_, &QProcess::readyReadStandardOutput, this, [this] {
        partial_ += proc_->readAllStandardOutput();
        qsizetype nl;
        while ((nl = partial_.indexOf('\n')) >= 0) {
            const bool wasActive = run_state_.active;
            gpustress::feed(run_state_, QString::fromUtf8(partial_.left(nl)));
            if (!wasActive && run_state_.active) {
                activeSinceMs_ = elapsed_.elapsed();
                lastMeterSecond_ = (activeSinceMs_ + 5000) / 1000 - 1;
            }
            if (!run_state_.active) activeSinceMs_ = -1;
            partial_.remove(0, nl + 1);
        }
        if (partial_.size() > 64 * 1024) partial_.clear();  // never a line that long
    });
    connect(proc_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus st) { finished(code, st == QProcess::CrashExit); });
    connect(proc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) finished(-1, true);
    });
    gpustress::store(record(QStringLiteral("running"), 0));  // left behind if the machine goes down
    proc_->start(program_, p.args);
    elapsed_.start();
    ticker_->start();
    run_->setText(tr("Stop"));
    setIdle(false);
    tick();
}

void GpuStressBox::tick() {
    if (!proc_) return;
    const qint64 s = elapsed_.elapsed() / 1000;
    if (s >= seconds_ + STUCK_GRACE_S) proc_->kill();  // recorded as not finished
    bool complete = false;
    if (!curveJournal_ || curveJournal_ != curvehistory::gpuJournalToken({}, &complete)) curveChanged_ = true;
    curveJournalVerified_ = curveJournalVerified_ && complete;
    if (meter_ && run_state_.active && activeSinceMs_ >= 0 && elapsed_.elapsed() - activeSinceMs_ >= 5000
        && s != lastMeterSecond_) {
        load_.intervals += int(s - lastMeterSecond_);
        lastMeterSecond_ = s;
        if (!meterPending_) { // never enqueue behind a blocked driver
            meterPending_ = true;
            meterRequestedMs_ = elapsed_.elapsed();
            QMetaObject::invokeMethod(meter_, [meter = meter_] { meter->read(); }, Qt::QueuedConnection);
        }
    }
    const QString what = runMode_ == gpustress::Mode::Vram ? (run_state_.vramProfile.isEmpty() || run_state_.vramProfile == "patterns" ? tr("VRAM") : tr("VRAM · %1").arg(run_state_.vramProfile)) : tr("Core");
    QString text = tr("%1 test on %2: %3 of %4 min, %n pass(es)", nullptr, plural(run_state_.passes))
                       .arg(what, deviceName_).arg(s / 60).arg(seconds_ / 60);
    text += QStringLiteral(" · ") + tr("%n error(s)", nullptr, plural(run_state_.errors));
    if (faults_ > 0) text += QStringLiteral(" · ") + tr("%n GPU error(s) in the kernel log", nullptr, faults_);
    status_->setVisible(true);
    status_->setText(text);
}

void GpuStressBox::finished(int exitCode, bool crashed) {
    if (!proc_ || settling_) return;
    ticker_->stop();
    stopMeter();
    if (!partial_.isEmpty()) gpustress::feed(run_state_, QString::fromUtf8(partial_));
    // The Xid that the failure caused is logged after the process is gone: keep counting faults a moment
    // (proc_ stays set, so onFault counts), with Start disabled, before the verdict is decided.
    settling_ = true;
    run_->setEnabled(false);
    const qint64 seconds = elapsed_.elapsed() / 1000;
    QTimer::singleShot(SETTLE_MS, this, [this, exitCode, crashed, seconds] { conclude(exitCode, crashed, seconds); });
}

QJsonObject GpuStressBox::record(const QString &verdict, qint64 seconds) const {
    QJsonObject result{
        {QStringLiteral("id"), id_}, {QStringLiteral("boot"), diagsrc::bootId()},
        {QStringLiteral("t"), QDateTime::currentSecsSinceEpoch()}, {QStringLiteral("mode"), gpustress::modeName(runMode_)},
        {QStringLiteral("pci"), pci_}, {QStringLiteral("device"), deviceName_},
        {QStringLiteral("mib"), run_state_.bytes / (1024 * 1024)}, {QStringLiteral("seconds"), seconds},
        {QStringLiteral("passes"), run_state_.passes}, {QStringLiteral("errors"), run_state_.errors},
        {QStringLiteral("faults"), faults_}, {QStringLiteral("verdict"), verdict},
        {QStringLiteral("curve"), curve_}};
    // The fingerprint of what was written: a profile saved again under the same name with other offsets differs.
    if (curveRecord_.contains(QStringLiteral("fp"))) result[QStringLiteral("curve_fp")] = curveRecord_.value(QStringLiteral("fp"));
    if (curveRecord_.contains(QStringLiteral("values"))) result[QStringLiteral("curve_values")] = curveRecord_.value(QStringLiteral("values"));
    result[QStringLiteral("requested_seconds")] = seconds_;
    // A scene or another Centurion writer may change the curve mid-test.
    // Such a run remains visible in history but does not establish a curve verdict.
    bool firstComplete=false, lastComplete=false;
    result[QStringLiteral("curve_unchanged")] = !curveChanged_ && curveJournal_ && curveJournal_ == curvehistory::gpuJournalToken({}, &firstComplete)
        && (curve_.isEmpty() || CurvePage::currentCurve(QStringLiteral("gpu")) == curveRecord_)
        && curveJournal_ == curvehistory::gpuJournalToken({}, &lastComplete);
    result["curve_journal_verified"] = curveJournalVerified_ && firstComplete && lastComplete;

    result[QStringLiteral("kernel_log")] = kernelObserved_ && kernelLive_;  // a pass without kernel events is weaker evidence
    if (!run_state_.load.isEmpty()) result[QStringLiteral("test_load")] = run_state_.load;  // "load" is what NVML measured
    if (run_state_.suite > 0) result[QStringLiteral("suite")] = run_state_.suite;
    if (!run_state_.loads.isEmpty()) result[QStringLiteral("test_loads")] = run_state_.loads;
    if (run_state_.activeSeconds > 0) result["active_s"] = run_state_.activeSeconds;
    if (!run_state_.driver.isEmpty()) result["driver"] = run_state_.driver;
    if (!run_state_.vramProfile.isEmpty()) result["vram_profile"] = run_state_.vramProfile;
    if (run_state_.bytes > 0) result["tested_bytes"] = run_state_.bytes;
    if (!run_state_.traffic.isEmpty()) result["traffic"] = run_state_.traffic;
    if (!run_state_.errorStats.isEmpty()) result["error_stats"] = run_state_.errorStats;
    if (!run_state_.experiment.isEmpty()) result[QStringLiteral("experiment")] = run_state_.experiment;
    if (!run_state_.timing.isEmpty()) result[QStringLiteral("submissions")] = run_state_.timing;
    if (!run_state_.reason.isEmpty()) result[QStringLiteral("reason")] = run_state_.reason;
    if (const auto measured = load_.summary(); !measured.isEmpty()) result[QStringLiteral("load")] = measured;
    return result;
}

void GpuStressBox::conclude(int exitCode, bool crashed, qint64 seconds) {
    settling_ = false;
    const gpustress::Verdict v = gpustress::verdict(run_state_, exitCode, crashed, cancelled_, faults_);
    auto result = record(gpustress::verdictName(v), seconds);
    const auto drop = gpustress::vramDrop(result, gpustress::load());
    if (drop) result["traffic_drop_pct"] = *drop;
    const bool saved = gpustress::store(result);
    proc_->deleteLater();
    proc_ = nullptr;
    operations::notifyChanged();
    run_->setText(tr("Start"));
    setIdle(true);
    run_->setEnabled(!devices_.isEmpty() && !blocked_);

    QString text;
    if (v == gpustress::Verdict::Pass)
        text = QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::OK,
            tr("No errors. A pass is evidence, not proof: the curve may still fail under another load.").toHtmlEscaped());
    else if (v == gpustress::Verdict::Fail)
        text = QStringLiteral("<span style='color:%1'>%2</span>").arg(theme::DANGER,
            (run_state_.deviceLost && run_state_.reason == QLatin1String("timeout") && !run_state_.errors && !faults_
                 ? tr("The GPU did not finish its work in time. The curve or offset in effect may be the cause, but so may the driver or another program using the GPU.")
             : run_state_.deviceLost
                 ? tr("The GPU was lost during the test. The curve or offset in effect is not stable.")
                 : tr("GPU errors: %1 wrong result(s) from the test, %2 GPU error(s) in the kernel log. The curve or offset in effect is not stable.")
                       .arg(run_state_.errors).arg(faults_)).toHtmlEscaped());
    else {
        text = tr("Not finished: the test was stopped or ended early (exit code %1).").arg(exitCode).toHtmlEscaped();
        if (!run_state_.msg.isEmpty() && run_state_.status == QLatin1String("init_failed")) text += QStringLiteral("<br>") + run_state_.msg.toHtmlEscaped();
    }
    if (const QString measured = gpustress::loadText(load_.summary()); !measured.isEmpty())
        text += QStringLiteral("<br>") + tr("Average under load: %1").arg(measured).toHtmlEscaped();
    const auto summary = load_.summary();
    if (const auto window = gpustress::windowText(summary); !window.isEmpty())
        text += QStringLiteral("<br>") + tr("Active window: %1").arg(window).toHtmlEscaped();
    if (!run_state_.experiment.isEmpty() && !summary.value("window_power_valid").toBool())
        text += QStringLiteral("<br>") + tr("Insufficient power samples for profile comparison.");
    const double gbps = run_state_.traffic.value("gbps").toDouble();
    if (run_state_.vramProfile.startsWith("combo-") || run_state_.vramProfile=="retention") {
        const auto heat = run_state_.loads.value(run_state_.experiment.value("profile").toString()).toObject();
        text += QStringLiteral("<br>") + tr("Checked compute passes: %1").arg(heat.value("passes").toInteger()).toHtmlEscaped();
    }
    if (gbps > 0) text += QStringLiteral("<br>") + tr("VRAM payload: %1 GB/s").arg(gbps, 0, 'f', 1).toHtmlEscaped();
    if (drop && *drop >= 5.0)
        text += QStringLiteral("<br>") + tr("VRAM throughput is %1% below the previous comparable run. This is a warning, not a test failure.").arg(*drop, 0, 'f', 1).toHtmlEscaped();
    if (!saved) text += QStringLiteral("<br>") + tr("The result could not be saved to %1.").arg(gpustress::stateFile()).toHtmlEscaped();
    status_->setVisible(true);
    status_->setText(text);
    if (v == gpustress::Verdict::Fail)
        Q_EMIT alert(tr("GPU test failed"), tr("%n error(s) during the GPU test.", nullptr, plural(run_state_.errors + faults_ + (run_state_.deviceLost ? 1 : 0))));
    fill();
}

void GpuStressBox::fill() {
    results_->clear();
    const QJsonArray all = gpustress::load();
    for (qsizetype i = all.size() - 1; i >= 0; --i) {
        const QJsonObject o = all.at(i).toObject();
        const QString v = o.value(QStringLiteral("verdict")).toString();
        const QString shown = v == QLatin1String("pass") ? tr("pass") : v == QLatin1String("fail") ? tr("fail")
            : v == QLatin1String("crashed") ? tr("machine went down") : tr("incomplete");
        const bool vram = o.value(QStringLiteral("mode")).toString() == QLatin1String("vram");
        const int faults = o.value(QStringLiteral("faults")).toInt();
        QString errors = QString::number(o.value(QStringLiteral("errors")).toInteger());
        if (faults > 0) errors += QStringLiteral(" + ") + tr("%n kernel", nullptr, faults);
        auto *it = new QTreeWidgetItem({
            QDateTime::fromSecsSinceEpoch(o.value(QStringLiteral("t")).toInteger()).toString(QStringLiteral("yyyy-MM-dd HH:mm")),
            vram ? (o.value("vram_profile").toString().isEmpty() || o.value("vram_profile").toString()=="patterns" ? tr("VRAM") : tr("VRAM · %1").arg(o.value("vram_profile").toString())) : (o.value("test_load").toString().isEmpty() ? tr("Core") : tr("Core · %1").arg(o.value("test_load").toString())), o.value(QStringLiteral("device")).toString(),
            vram ? tr("%1 MiB").arg(o.value(QStringLiteral("mib")).toInteger()) : QStringLiteral("-"),
            tr("%n min", nullptr, int(o.value(QStringLiteral("seconds")).toInteger() / 60)),
            QString::number(o.value(QStringLiteral("passes")).toInteger()), errors, shown,
            curvevalues::label(o.value(QStringLiteral("curve")).toString(), o.value(QStringLiteral("curve_fp")).toString())});
        const char *color = v == QLatin1String("pass") ? theme::OK : v == QLatin1String("fail") || v == QLatin1String("crashed") ? theme::DANGER : theme::MUTED;
        QStringList details;
        const auto summary = o.value("load").toObject();
        if (const auto measured = gpustress::loadText(summary); !measured.isEmpty()) details << tr("Average under load: %1").arg(measured);
        if (const auto window = gpustress::windowText(summary); !window.isEmpty()) details << tr("Active window: %1").arg(window);
        const double gbps = o.value("traffic").toObject().value("gbps").toDouble();
        if (gbps > 0) details << tr("VRAM payload: %1 GB/s").arg(gbps, 0, 'f', 1);
        if (o.value("traffic_drop_pct").toDouble() >= 5.0)
            details << tr("VRAM throughput is %1% below the previous comparable run. This is a warning, not a test failure.").arg(o.value("traffic_drop_pct").toDouble(), 0, 'f', 1);
        for (int column : {1, 7}) it->setToolTip(column, details.join(QLatin1Char('\n')));
        it->setForeground(7, QColor(QLatin1String(color)));
        results_->addTopLevelItem(it);
    }
    results_->setVisible(!theme::experimentalEnabled() && !all.isEmpty());  // Experimental: CurvePage's joint table
    Q_EMIT resultsChanged();
}

#include "gpustressbox.moc"
