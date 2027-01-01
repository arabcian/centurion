// GPU Curve on the real NvidiaTab and VfCurveWidget, without hardware:
//  - NVML is tests/fake_nvml.cpp (LD_LIBRARY_PATH), CUDA is tests/fake_cuda.cpp;
//  - nvidia-smi is a script in a temporary directory;
//  - the SM probe child is this binary (applicationFilePath() --vf-clock-probe);
//  - root helpers are the privileged:: stand-ins below: nothing is written anywhere.
// Arguments: none (full run), "--minimal" (NVML without utilisation/P-state symbols), "--widget" (the graph alone),
// "--steady" (the readouts under the graph never move it; CENTURION_TEST_QM names a translation to load),
// "--edit" (dragging, undo, reset and what counts as an unsaved edit).
#include "../src/nvidiatab.h"
#include "../src/theme.h"
#include "../src/trialbar.h"
#include "../src/privileged.h"
#include "../src/unlock.h"
#include "../src/vfclockprobe.h"
#include "../src/vfcurvewidget.h"

#include <QRandomGenerator>
#include <QRegularExpression>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFrame>
#include <QHelpEvent>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QToolTip>
#include <QTranslator>
#include <QWheelEvent>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <signal.h>
#include <utility>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAILED %s line %d\n", #x, __LINE__); return EXIT_FAILURE; } } while (0)

// ── privileged stand-ins: replies are queued, nothing runs as root ─────────
namespace {
QList<QJsonObject> helperCalls;
QString pendingOp;
privileged::Callback pendingReply;
std::function<void()> pendingTimeout;
void reply(QJsonObject json) { std::exchange(pendingReply, {})({true, std::move(json), {}}); }
}
namespace privileged {
QString helperPath(const QString &) { return QStringLiteral("/nonexistent-centurion-test/helper"); }
QString pkexecPath() { return QStringLiteral("/nonexistent-centurion-test/pkexec"); }
QString Result::message() const { return error; }
QStringList activeOperations() { return {}; }
QStringList operationHistory() { return {}; }
bool resourceActive(const QString &) { return false; }
bool coSearchActive() { return false; }
void dropKeptPassword() {}
void run(const QString &, const QJsonObject &payload, QObject *, Callback cb, int) {
    helperCalls.append(payload);
    pendingOp = payload.value(QStringLiteral("op")).toString();
    pendingReply = std::move(cb);
}
void run(const QString &, const QByteArray &payload, QObject *context, Callback cb, int timeout) {
    run(QString(), QJsonDocument::fromJson(payload).object(), context, std::move(cb), timeout);
}
void runUntilExit(const QString &h, const QJsonObject &payload, QObject *ctx, Callback cb, int timeout,
                  std::function<void()> onTimeout, std::uint64_t) {
    pendingTimeout = std::move(onTimeout);
    run(h, payload, ctx, std::move(cb), timeout);
}
}  // namespace privileged
namespace smart { bool silentHelperAccess() { return true; } }

struct NvidiaTabTestAccess {
    NvidiaTab &t;
    void skipFirstRead() { t.firstShow_ = false; }
    void pciDevices(const QString &path) { t.pciDevicesDir_ = path; }
    // A helper read succeeded: edits may be applied again (audit NV-05/18: a failed write withdraws this).
    void readAgain() { t.curveReadbackValid_ = true; t.memReadbackKnown_ = true; }
    void load(const QJsonArray &points, const QString &uuid) {
        t.takeGpuPoints(points, true);
        t.memReadbackKnown_ = true;
        t.readGpuDevice_ = QJsonObject{{QStringLiteral("uuid"), uuid}};
    }
    QPushButton *live() { return t.liveButton_; }
    QComboBox *powerMizer() { return t.powerMizer_; }
    bool closingStats() { return t.statusClosing_; }
    void sensorStream(QProcess *p) { t.sensorStream_ = p; }
    QProcess *sensorStream() { return t.sensorStream_; }
    void startTimer(int ms) { t.statsTimer_->start(ms); }
    void retired() { t.retiringSensorStream_ = nullptr; }
    /// readCurve() with `points` in place of the root helper's result file.
    void read(const QJsonArray &points, const QString &uuid) {
        t.runHelper({{"op", "read_gpu_curve"}}, {}, {}, [this, points, uuid](bool ok, const QJsonObject &) {
            t.curveReadbackValid_ = false;
            if (ok) load(points, uuid);
        });
    }
    void helper(const char *op) { t.runHelper({{"op", QLatin1String(op)}}, {}, {}); }
    QString liveText() { return t.liveLabel_->text(); }
    void showClock(unsigned mhz) { t.clockMHz_ = mhz; t.updateClock(false); }
    void showProbe(const QString &text) { t.probeResult_->setText(text); }
    QLabel *liveLabel() { return t.liveLabel_; }
    QLabel *probeLabel() { return t.probeResult_; }
    QPushButton *probeButton() { return t.probeBtn_; }
    QProcess *voltageJob() { return t.voltageJob_; }
    QProcess *clockJob() { return t.clockJob_; }
    void tools(const QStringList &paths) { t.voltageTools_ = paths; }
    QStringList tools() { return t.voltageTools_; }
    void kick() { t.pollStats(); }
    bool poll() {
        QElapsedTimer deadline; deadline.start();
        // A helper write closed the driver session: wait for that, then ask as the timer would.
        while (t.statusClosing_) {
            if (deadline.elapsed() > 4000) return false;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
        t.statsBackoff_.invalidate();
        t.pollStats();
        while (t.statsPending_) {
            if (deadline.elapsed() > 4000) return false;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
        return true;
    }
    bool pendingStats() const { return t.statsPending_; }
    // Each reading stands in a tile whose caption names it; the figures share one colour.
    QSet<QString> metricCaptions() const {
        QSet<QString> captions;
        for (auto *label : {t.temp_, t.hotspot_, t.vram_, t.power_, t.clock_, t.memClock_, t.usage_, t.throttle_}) {
            const auto texts = label->parentWidget()->findChildren<QLabel *>();
            if (std::any_of(texts.cbegin(), texts.cend(), [label](const QLabel *l) { return l != label && l->text() == label->accessibleDescription(); }))
                captions.insert(label->accessibleDescription());
        }
        return captions;
    }
    void stopTimer() { t.statsTimer_->stop(); }
    // Experimental sets the figure large and names only the memory; both modes show the same two numbers.
    QString usage() {
        QString text = t.usage_->text();
        if (!theme::experimentalEnabled()) return text;
        return text == QStringLiteral("—") ? QStringLiteral("GPU — · MEM —") : QStringLiteral("GPU ") + text + QLatin1Char(' ') + t.memoryUse_->text().replace(QStringLiteral("memory"), QStringLiteral("MEM"));
    }
    QString usageTip() { return t.usage_->toolTip(); }
    QString state() { return t.state_->text().remove(QStringLiteral("· ")); }
    QString clock() {
        QString text = t.clock_->text();
        text.remove(QRegularExpression(QStringLiteral("<[^>]*>"))).replace(QChar(0xa0), QLatin1Char(' ')).replace(QStringLiteral("&nbsp;"), QStringLiteral(" "));
        return text == QStringLiteral("—") ? QStringLiteral("— MHz") : text.simplified();  // Experimental: no unit without a figure
    }
    void probe() { t.probeClock(); }
    QString probeText() { return t.probeResult_->text(); }
    bool probeEnabled() { return t.probeBtn_->isEnabled(); }
    QString log() { return t.log_->toPlainText(); }
    void plan() { t.planUndervolt(); }
    void history(const QString &journal) { t.evidenceSources_.journal = t.evidenceSources_.exposure = journal; }
    QString profile(const QString &name) { return t.profiles_->itemText(t.profiles_->findData(name)); }
    NvidiaTab *tab() { return &t; }
    VfCurveWidget *curve() { return t.vf_; }
    QSpinBox *cap() { return t.coreCapSpin_; }
    QSpinBox *comp() { return t.capCompSpin_; }
    int flatFrom() { return t.flatFrom_; }
    int flatMhz() { return t.flatMhz_; }
    QJsonObject draft() { return t.draftProfileData(); }
    QVector<QPointF> base() { return t.base_; }
    QVector<int> ids() { return t.pointIds_; }
    void undo() { t.restoreCurveDraft(false); }
    void redo() { t.restoreCurveDraft(true); }
    void setBusy(bool busy) { t.busy_ = busy; }
    void capFile(const QString &path) { t.coreCapFile_ = path; }
    void files(const QString &base) { t.configFile_ = base + "/config.json"; t.profilesDir_ = base; t.memLockFile_ = base + "/mem-lock"; }
    void refresh() { t.refreshProfiles(); }
    void gpuName(const QString &name) { t.readGpuName_ = name; }
    // What a helper read leaves behind for test evidence: the card's address, memory offset and limits.
    void identity(const QJsonObject &readback) { t.readGpuDevice_["pci"] = QStringLiteral("00000000:01:00.0"); t.evidenceReadback_ = readback; }
    QJsonObject device() const { return t.readGpuDevice_; }
    QVector<int> pointIds() const { return t.pointIds_; }
    void uuid(const QString &uuid) { t.readGpuDevice_["uuid"] = uuid; }
    void setOffset(int i, int mhz) { t.setOffsetClamped(i, mhz); t.curveModified_ = true; t.recompute(); }
    int offset(int i) { return t.offsetOf(i); }
    void saveAs() { t.saveProfileAs(); }
    void syncCap() { t.syncCoreCap(); }
    void apply() { t.applyOffsets(); }
    void loadProfile(const QJsonObject &data) { t.applyProfileToUi(data, QStringLiteral("test")); }
    TrialBar *trial() { return t.trial_; }
    void startTrial() { t.startTrial(); }
    QSpinBox *point() { return t.pointSpin_; }
    QSpinBox *core() { return t.coreSpin_; }
    QSpinBox *mem() { return t.memSpin_; }
    QSpinBox *lockMin() { return t.lockMinSpin_; }
    QSpinBox *lockMax() { return t.lockMaxSpin_; }
    QSpinBox *flat() { return t.flattenSpin_; }
    QList<QLabel *> facts() { return {t.selLabel_, t.voltLabel_, t.freqLabel_, t.offLabel_}; }
    int undoSteps() { return int(t.undoCurve_.size()); }
    bool unsaved() { return t.draftProfileData() != t.lastReadDraft_; }
    void lock() { t.vramLock(); }
    void results(const QString &path) { t.runDir_ = path; }
    void readCurve() { t.readCurve(); }
    void validate() { t.validateDraft(); }
    bool busy() const { return t.busy_; }
    void unread() { t.curveReadbackValid_ = false; }
    QPushButton *restoreEdits() { return t.restoreEditsBtn_; }
    void driverHangs() { t.statsPending_ = true; t.statusTimedOut_ = false; t.sampleAge_.start(); }
};

struct VfCurveWidgetTestAccess {
    VfCurveWidget &w;
    QStringList notes(int i) const { return w.pointNotes(i); }
    const QVector<QPointF> &live() { return w.live_; }
    qint64 background() { return w.background_.isNull() ? 0 : w.background_.cacheKey(); }
    QString anomaly(int i) { return w.anomaly(i); }
    // Everything paintEvent draws for one live point: guides, tags and ring.
    QRegion marker(QPointF v) {
        const QRectF r = w.plotRect();
        const QPointF pos = w.toPixel(v, r);
        QRegion out;
        out += QRectF(r.left() - 2, pos.y() - 3, pos.x() - r.left() + 4, 6).toAlignedRect();
        out += QRectF(pos.x() - 3, pos.y() - 2, 6, r.bottom() - pos.y() + 4).toAlignedRect();
        out += QRectF(0, pos.y() - 9, r.left(), 18).toAlignedRect();
        out += QRectF(std::clamp(pos.x() - 38, 0., std::max(0., w.width() - 76.)), r.bottom() + 1, 76, 18).toAlignedRect();
        out += QRectF(pos.x() - 14, pos.y() - 14, 28, 28).toAlignedRect();
        return out & w.rect();
    }
    bool dragging() const { return w.dragIndex_ >= 0 || w.groupDrag_; }
    QRectF plot() const { return w.plotRect(); }
    double top() const { return w.yMax_; }
    double mhzPerPx() const { return (w.yMax_ - w.yMin_) / w.plotRect().height(); }
    QPointF pixel(int i) { return w.toPixel(w.pts_[i], w.plotRect()); }
    void select(int from, int to) {
        w.sel_.clear();
        for (int i = from; i <= to; ++i) w.sel_.insert(i);
        w.cur_ = to;
        Q_EMIT w.selectionChanged();
    }
};

namespace {
struct PaintRegions : QObject {
    QRegion seen;
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::Paint) seen += static_cast<QPaintEvent *>(e)->region();
        return false;
    }
};
QString dir;  // temporary directory: fake nvidia-smi, its mode and call log

template<class F> bool waitFor(F done, int ms) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return true;
}
void settle(int ms) { waitFor([] { return false; }, ms); }
void write(const QString &name, const QByteArray &data) {
    QFile f(dir + '/' + name);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(data);
}
QByteArray read(const QString &name) {
    QFile f(dir + '/' + name);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
int calls(const QString &name) { return int(read(name).count('\n')); }

constexpr auto UUID = "GPU-11111111-2222-3333-4444-555555555555";
int baseMhz(int i) { return i ? std::min(2790, 915 + 15 * i) : 210; }
QJsonArray readback(int shift = 0) {  // shift: the base moving with temperature
    QJsonArray points;
    for (int i = 0; i < 127; ++i)
        points.append(QJsonObject{{"domain", "gpu"}, {"index", i}, {"volt_uV", 450000 + 5000 * i},
                                  {"freq_kHz", (baseMhz(i) + shift) * 1000}, {"freq_offset_kHz", 0},
                                  {"base_kHz", (baseMhz(i) + shift) * 1000}});
    return points;
}

// Accept the next modal dialog after adjusting it.
void onDialog(std::function<void(QDialog *)> edit) {
    QTimer::singleShot(0, [edit] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) { QTimer::singleShot(10, [edit] { onDialog(edit); }); return; }
        edit(dialog);
    });
}
void unlockUi(QWidget *window) {
    auto &manager = unlock::Manager::instance();
    manager.requestUnlock(window);
    if (pendingOp != QStringLiteral("pin_status")) return;
    QTimer::singleShot(0, window, [] {
        if (auto *dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
            dialog->setTextValue(QStringLiteral("1234"));
            dialog->accept();
        }
    });
    reply({{"ok", true}, {"pin_set", true}, {"unlocked", true}});
    if (pendingOp == QStringLiteral("unlock")) reply({{"ok", true}, {"unlocked", true}});
}
bool alive(qint64 pid) {
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly)) return false;
    const auto fields = stat.readAll().split(')');
    return fields.size() > 1 && !fields.last().trimmed().startsWith('Z');
}
qint64 lastPid(const QString &file) {
    const auto lines = read(file).trimmed().split('\n');
    return lines.isEmpty() ? 0 : lines.last().split(' ').value(0).toLongLong();
}
}  // namespace

// ── #1 measured voltage, estimate, failures, timeout and process lifetime ──
static int voltage(NvidiaTab &tab, NvidiaTabTestAccess &a) {
    auto *curve = a.curve();
    VfCurveWidgetTestAccess w{*curve};
    const int before = calls("smi-calls");
    write("smi-mode", "875");
    a.live()->setChecked(true);
    CHECK(a.voltageJob());
    CHECK(a.liveText().contains("estimated"));  // first poll: estimate until the measurement lands
    CHECK(waitFor([&] { return !a.voltageJob(); }, 3000));
    CHECK(w.live() == QVector<QPointF>{QPointF(875, 2265)});
    CHECK(a.liveText() == QStringLiteral("2265 MHz · measured 875.0 mV"));
    CHECK(read("smi-calls").contains(QByteArray(" -i ") + UUID + " -q -d VOLTAGE"));
    CHECK(calls("smi-calls") == before + 1);

    // One N/A: estimate, never the older measurement.
    write("smi-mode", "na");
    CHECK(a.poll());
    CHECK(waitFor([&] { return !a.voltageJob(); }, 3000));
    CHECK(a.liveText() == QStringLiteral("2265 MHz · estimated 900.0 mV"));
    CHECK(w.live() == QVector<QPointF>{QPointF(900, 2265)});
    // A second failure stops probing until the live view is switched on again.
    write("smi-mode", "zero");
    CHECK(a.poll());
    CHECK(waitFor([&] { return !a.voltageJob(); }, 3000));
    const int stopped = calls("smi-calls");
    CHECK(a.poll());
    CHECK(a.poll());
    CHECK(!a.voltageJob() && calls("smi-calls") == stopped);
    CHECK(a.liveText().contains("estimated"));
    a.live()->setChecked(false);
    CHECK(w.live().isEmpty() && a.liveText().isEmpty());
    write("smi-mode", "garbage");
    a.live()->setChecked(true);
    CHECK(waitFor([&] { return !a.voltageJob(); }, 3000));
    CHECK(calls("smi-calls") == stopped + 1 && a.liveText().contains("estimated"));

    // A late reply after switching off is dropped.
    a.live()->setChecked(false);
    write("smi-mode", "late");
    a.live()->setChecked(true);
    CHECK(a.voltageJob());
    a.live()->setChecked(false);
    settle(700);
    CHECK(w.live().isEmpty() && a.liveText().isEmpty());

    // Delay: killed at 1.4 s, counted as a failure.
    write("smi-mode", "slow");
    a.live()->setChecked(true);
    QElapsedTimer timer;
    timer.start();
    CHECK(waitFor([&] { return !a.voltageJob(); }, 4000));
    CHECK(timer.elapsed() >= 1300 && timer.elapsed() < 2500);
    CHECK(a.liveText().contains("estimated"));

    // Hiding the tab ends a running nvidia-smi and the live view.
    a.live()->setChecked(false);
    a.live()->setChecked(true);
    CHECK(waitFor([&] { return a.voltageJob() && a.voltageJob()->state() == QProcess::Running && lastPid("smi-calls"); }, 2000));
    settle(100);
    const qint64 pid = lastPid("smi-calls");
    CHECK(alive(pid));
    tab.hide();
    CHECK(!a.voltageJob() && !a.live()->isChecked() && a.liveText().isEmpty() && w.live().isEmpty());
    CHECK(waitFor([&] { return !alive(pid); }, 2000));
    tab.show();
    a.stopTimer();
    CHECK(a.poll());

    // Reopening brings the live view back by itself; a click that turns it off holds.
    CHECK(a.live()->isChecked());
    a.live()->click();
    CHECK(a.poll());
    CHECK(!a.live()->isChecked() && a.liveText().isEmpty());
    a.live()->click();
    CHECK(a.live()->isChecked());
    CHECK(waitFor([&] { return !a.voltageJob(); }, 4000));
    a.live()->setChecked(false);

    // No nvidia-smi installed: estimates only, nothing started.
    a.tools({dir + QStringLiteral("/missing-nvidia-smi")});
    const int none = calls("smi-calls");
    a.live()->setChecked(true);
    CHECK(!a.voltageJob() && calls("smi-calls") == none && a.liveText().contains("estimated"));
    // Equal readback points: one ring per candidate, the range and their count.
    qputenv("CENTURION_FAKE_NVML_CLOCK", "2790");
    CHECK(a.poll());
    CHECK(w.live().size() == 2 && a.liveText() == QStringLiteral("2790 MHz · estimated 1075.0–1080.0 mV (2 candidates)"));
    qputenv("CENTURION_FAKE_NVML_CLOCK", "5000");
    CHECK(a.poll());
    CHECK(w.live().isEmpty() && a.liveText() == QStringLiteral("5000 MHz · outside curve"));
    qputenv("CENTURION_FAKE_NVML_CLOCK", "2265");
    a.live()->setChecked(false);
    a.tools({dir + QStringLiteral("/nvidia-smi")});

    // Another GPU's readback: no live view, no process.
    a.load(readback(), QStringLiteral("GPU-99999999-2222-3333-4444-555555555555"));
    a.live()->setChecked(true);
    CHECK(!a.live()->isChecked() && !a.voltageJob() && w.live().isEmpty());
    CHECK(a.liveText() == QStringLiteral("Read the curve and verify the GPU first."));
    a.load(readback(), QString::fromLatin1(UUID));
    return EXIT_SUCCESS;
}

// ── #9 / #10 utilisation and P-state ───────────────────────────────────────
static int status(NvidiaTabTestAccess &a, bool minimal) {
    if (minimal) {
        CHECK(a.poll());
        CHECK(a.usage() == QStringLiteral("GPU — · MEM —") && a.state() == QStringLiteral("P—"));
        CHECK(a.clock() == QStringLiteral("2265 MHz"));
        return EXIT_SUCCESS;
    }
    CHECK(a.usageTip().contains("read/write"));
    const std::pair<const char *, const char *> usage[]{{"0,100", "GPU 0% · MEM 100%"}, {"100,0", "GPU 100% · MEM 0%"},
                                                         {"101,5", "GPU — · MEM —"}, {"5,101", "GPU — · MEM —"}};
    for (const auto &[value, text] : usage) {
        qputenv("CENTURION_FAKE_NVML_UTIL", value);
        CHECK(a.poll());
        CHECK(a.usage() == QString::fromUtf8(text));
    }
    const std::pair<const char *, const char *> states[]{{"0", "P0"}, {"8", "P8"}, {"15", "P15"}, {"32", "P—"}, {"16", "P—"}};
    for (const auto &[value, text] : states) {
        qputenv("CENTURION_FAKE_NVML_PSTATE", value);
        CHECK(a.poll());
        CHECK(a.state() == QString::fromUtf8(text));
    }
    qputenv("CENTURION_FAKE_NVML_PSTATE", "8");
    qputenv("CENTURION_FAKE_NVML_UTIL", "12,34");
    CHECK(a.poll());
    CHECK(a.state() == QStringLiteral("P8"));
    qputenv("CENTURION_FAKE_NVML_LOST", "1");
    CHECK(a.poll());
    CHECK(a.usage() == QStringLiteral("GPU — · MEM —") && a.state() == QStringLiteral("P—"));
    CHECK(a.clock() == QStringLiteral("— MHz"));
    qunsetenv("CENTURION_FAKE_NVML_LOST");
    qunsetenv("CENTURION_FAKE_NVML_PSTATE");
    qunsetenv("CENTURION_FAKE_NVML_UTIL");
    CHECK(a.poll());
    return EXIT_SUCCESS;
}

// ── an idle card, and a curve read, leave the gauges running ───────────────
static int idleCard(NvidiaTabTestAccess &a) {
    // The page's timer samples an idle card (0 %) like a busy one. PR 58 closed the driver there and asked again ten
    // seconds later: the gauges stood still, the sensor stream ended ("—") and the PowerMizer box stayed grey.
    qputenv("CENTURION_FAKE_NVML_UTIL", "0,0");
    auto *stream = new QProcess;  // stands for the root nvcurve-sensors, which ends when its stdin closes
    stream->start(QStringLiteral("cat"), QStringList{});
    CHECK(stream->waitForStarted(2000));
    a.sensorStream(stream);
    CHECK(a.poll());
    CHECK(a.usage() == QStringLiteral("GPU 0% · MEM 0%") && !a.closingStats());
    CHECK(a.powerMizer()->isEnabled() && a.powerMizer()->count() == 3 && a.powerMizer()->currentData() == QStringLiteral("adaptive"));
    a.startTimer(50);
    for (const char *mhz : {"180", "210", "240"}) {
        qputenv("CENTURION_FAKE_NVML_CLOCK", mhz);
        CHECK(waitFor([&] { return a.clock() == QLatin1String(mhz) + QStringLiteral(" MHz"); }, 2000));
        CHECK(a.powerMizer()->isEnabled() && a.sensorStream() == stream && stream->state() == QProcess::Running);
    }
    a.stopTimer();
    qunsetenv("CENTURION_FAKE_NVML_CLOCK");
    CHECK(a.poll());

    // Read Curve: "Show live V/F" stays on, the stream and the box are left alone.
    a.load(readback(), QString::fromLatin1(UUID));
    CHECK(a.poll());
    CHECK(a.live()->isChecked());
    a.read(readback(), QString::fromLatin1(UUID));
    CHECK(pendingOp == QStringLiteral("read_gpu_curve") && a.live()->isChecked() && !a.closingStats());
    reply({{"ok", true}});
    CHECK(a.live()->isChecked() && a.powerMizer()->isEnabled() && a.sensorStream() == stream);
    // Not one the user switched off.
    a.live()->click();
    a.read(readback(), QString::fromLatin1(UUID));
    reply({{"ok", true}});
    CHECK(a.poll());
    CHECK(!a.live()->isChecked());
    a.live()->click();
    CHECK(a.live()->isChecked());

    // A write lets the driver go and ends the stream. The box comes back with the sample asked for right after it.
    a.helper("set_powermizer");
    CHECK(!a.sensorStream() && !a.powerMizer()->isEnabled());
    CHECK(waitFor([&] { return stream->state() == QProcess::NotRunning; }, 2000));
    reply({{"ok", true}});
    CHECK(waitFor([&] { return a.powerMizer()->isEnabled(); }, 2000));  // the page's timer is stopped
    a.retired();
    delete stream;
    // A curve that could not be read is not the card's own any more: no live marks on it.
    a.read(readback(), QString::fromLatin1(UUID));
    pendingReply({false, {}, QStringLiteral("no answer")});
    CHECK(!a.live()->isChecked());
    CHECK(a.poll());
    CHECK(!a.live()->isChecked());
    qunsetenv("CENTURION_FAKE_NVML_UTIL");
    return EXIT_SUCCESS;
}

// ── #5 SM clock probe ─────────────────────────────────────────────────────
static int probe(NvidiaTab &tab, NvidiaTabTestAccess &a) {
    CHECK(calls("probe-calls") == 0);  // opening, polling and the live view never start CUDA
    const auto run = [&](const char *mode, const QByteArray &output = {}, int exitCode = 0) {
        qputenv("CENTURION_TEST_PROBE", mode);
        qputenv("CENTURION_TEST_PROBE_OUT", output);
        qputenv("CENTURION_TEST_PROBE_EXIT", QByteArray::number(exitCode));
        a.probe();
        return waitFor([&] { return !a.clockJob(); }, 15000);
    };
    CHECK(run("canned", "2000 1880.00\n2000 1890.00\n2000 1900.00\n2000 1990.00\n"));
    CHECK(a.probeText() == QStringLiteral("Possible stretching · gap 5.3%") && a.probeEnabled());
    CHECK(a.log().contains("Reported / effective SM clock (MHz), accepted samples\n2000 1880.00\n2000 1890.00"));
    CHECK(read("probe-calls").contains(QByteArray("--vf-clock-probe ") + UUID));
    CHECK(run("canned", "2000 1980\n2000 1985\n2000 1990\n2000 1975\n"));
    CHECK(a.probeText() == QStringLiteral("SM gap 0.9%"));  // median of 0.5, 0.75, 1, 1.25
    CHECK(run("canned", {}, 3) && a.probeText() == QStringLiteral("Clocks unstable · retry"));
    CHECK(run("canned", {}, 2) && a.probeText() == QStringLiteral("CUDA measurement unavailable"));
    CHECK(run("canned", "2000 1880\n", 0) && a.probeText() == QStringLiteral("CUDA measurement unavailable"));
    // Busy or hidden: nothing starts.
    const int count = calls("probe-calls");
    a.setBusy(true);
    a.probe();
    a.setBusy(false);
    CHECK(!a.clockJob() && calls("probe-calls") == count);
    // Closing the tab ends the child.
    qputenv("CENTURION_TEST_PROBE", "hang");
    a.probe();
    CHECK(a.clockJob() && !a.probeEnabled() && a.probeText() == QStringLiteral("Sampling…"));
    CHECK(waitFor([&] { return calls("probe-calls") == count + 1; }, 3000));
    const qint64 pid = lastPid("probe-calls");
    tab.hide();
    CHECK(!a.clockJob() && a.probeEnabled() && a.probeText().isEmpty());
    CHECK(waitFor([&] { return !alive(pid); }, 2000));
    a.probe();
    CHECK(!a.clockJob());
    tab.show();
    a.stopTimer();
    CHECK(a.poll());

    // The real vfprobe::run against fake CUDA and NVML.
    CHECK(run("real") && a.probeText() == QStringLiteral("SM gap 0.0%"));
    CHECK(a.log().endsWith(QStringLiteral("accepted samples\n") + QStringLiteral("2000 2000.00\n").repeated(7) + QStringLiteral("2000 2000.00")));
    // The first two of ten samples are discarded.
    qputenv("CENTURION_FAKE_CUDA_SAMPLES", "5000000:5500000,5000000:5500000,11000000:5500000,11000000:5500000,"
                                           "11000000:5500000,11000000:5500000,11000000:5500000,11000000:5500000,"
                                           "11000000:5500000,11000000:5500000");
    CHECK(run("real") && a.probeText() == QStringLiteral("SM gap 0.0%") && !a.log().endsWith("909.09"));
    qputenv("CENTURION_FAKE_CUDA_SAMPLES", "10400000:5500000");  // 1890.9 MHz effective, 5.5 % gap
    CHECK(run("real") && a.probeText() == QStringLiteral("Possible stretching · gap 5.5%"));
    qputenv("CENTURION_FAKE_CUDA_SAMPLES", "11000000:5500000,10400000:5500000");  // half the samples
    CHECK(run("real") && a.probeText() == QStringLiteral("SM gap 2.7%"));
    // Samples outside 5–6 ms are dropped: fewer than four valid ones.
    qputenv("CENTURION_FAKE_CUDA_SAMPLES", "8000000:4000000,11000000:5500000,13000000:6500000");
    CHECK(run("real") && a.probeText() == QStringLiteral("Clocks unstable · retry"));
    qunsetenv("CENTURION_FAKE_CUDA_SAMPLES");
    // SM clock moving during a sample.
    qputenv("CENTURION_FAKE_NVML_SM", "2000,2015");
    CHECK(run("real") && a.probeText() == QStringLiteral("Clocks unstable · retry"));
    qunsetenv("CENTURION_FAKE_NVML_SM");
    // CUDA lists the GPUs in another order than NVML: matched by UUID.
    qputenv("CENTURION_FAKE_CUDA_UUIDS", "aaaaaaaabbbbccccddddeeeeeeeeeeee,11111111222233334444555555555555");
    CHECK(run("real") && a.probeText() == QStringLiteral("SM gap 0.0%"));
    qputenv("CENTURION_FAKE_CUDA_UUIDS", "aaaaaaaabbbbccccddddeeeeeeeeeeee");
    CHECK(run("real") && a.probeText() == QStringLiteral("CUDA measurement unavailable"));
    qunsetenv("CENTURION_FAKE_CUDA_UUIDS");
    qputenv("CENTURION_FAKE_CUDA_JIT_FAIL", "1");
    CHECK(run("real") && a.probeText() == QStringLiteral("CUDA measurement unavailable"));
    qunsetenv("CENTURION_FAKE_CUDA_JIT_FAIL");
    // Invalid identities never load a library.
    for (const char *id : {"", "GPU-1", "11111111-2222-3333-4444-555555555555xxxx", "GPU-11111111-2222-3333-4444-5555555555555"})
        CHECK(vfprobe::run(id) == 2);
    // A hung child is killed after 10 s.
    QElapsedTimer timer;
    timer.start();
    CHECK(run("hang") && timer.elapsed() >= 9500 && a.probeText() == QStringLiteral("CUDA measurement unavailable"));
    return EXIT_SUCCESS;
}

// ── Apply / trial revert outcomes and the core cap the tab did not set ─────
static int applying(NvidiaTabTestAccess &a) {
    a.load(readback(), QString::fromLatin1(UUID));
    write("core-cap", R"({"max_mhz":null})");
    a.capFile(dir + "/core-cap");
    a.syncCap();
    // Compensation without a cap is not sent (the helper refuses it) and survives such a profile.
    a.comp()->setValue(90);
    CHECK(a.cap()->value() < 210 && a.draft().value("gpu_clock_comp_mhz").isNull());
    a.loadProfile({{"curve_deltas", QJsonObject{{"95", 15000}}}, {"gpu_clock_cap_mhz", QJsonValue()}, {"gpu_clock_comp_mhz", QJsonValue()}});
    CHECK(a.comp()->value() == 90);
    // A refused Apply keeps the draft and can be sent again.
    const auto draft = a.draft();
    for (int i = 0; i < 2; ++i) {
        a.readAgain();
        helperCalls.clear();
        a.apply();
        CHECK(helperCalls.size() == 1 && pendingOp == QStringLiteral("apply_gpu_offsets"));
        reply({{"ok", false}});
        CHECK(a.draft() == draft);
        // What the GPU holds is not known after a failed write: nothing is sent before a new read.
        helperCalls.clear();
        a.apply();
        CHECK(helperCalls.isEmpty());
    }
    a.readAgain();
    // A recorded cap counts only for the card, driver and VBIOS it was written on.
    const auto capRecord = [&](int mhz) {
        write("core-cap", QJsonDocument(QJsonObject{{"max_mhz", mhz}, {"device", a.device()}}).toJson());
    };
    // A cap set elsewhere (scene, autoload, CLI) is shown first, not released.
    capRecord(2490);
    helperCalls.clear();
    a.apply();
    CHECK(helperCalls.isEmpty() && a.cap()->value() == 2400);
    a.apply();
    CHECK(helperCalls.size() == 1);
    CHECK(helperCalls.first().value("profile_data").toObject().value("gpu_clock_cap_mhz").toInt() == 2400);
    reply({{"ok", false}});
    a.readAgain();
    // Turned off on purpose afterwards: released.
    a.cap()->setValue(0);
    helperCalls.clear();
    a.apply();
    CHECK(helperCalls.size() == 1);
    CHECK(helperCalls.first().value("profile_data").toObject().value("gpu_clock_cap_mhz").isNull());
    reply({{"ok", false}});
    a.readAgain();
    // An apply that ends after the time-out, with no root trial receipt: no countdown that could reset
    // something else. The root worker owns the revert (audit NV-01/39).
    a.trial()->findChild<QCheckBox *>()->setChecked(true);
    a.apply();
    CHECK(pendingTimeout);
    std::exchange(pendingTimeout, {})();
    CHECK(!a.trial()->running() && pendingReply);
    std::exchange(pendingReply, {})({false, {}, QStringLiteral("timed out")});
    CHECK(!a.trial()->running() && a.log().contains("Managed trial receipt missing"));
    a.trial()->findChild<QCheckBox *>()->setChecked(false);
    a.readAgain();
    // A click on a selected point is no edit: a pending flatten stays. A drag is one.
    a.loadProfile({{"flatten_from", 90}, {"flatten_mhz", 2400}});
    a.curve()->resize(1200, 520);
    VfCurveWidgetTestAccess w{*a.curve()};
    w.select(95, 95);
    const auto mouse = [&](QEvent::Type type, QPointF at) {
        QMouseEvent e(type, at, at, Qt::LeftButton, type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(a.curve(), &e);
    };
    const auto before = a.curve()->points();
    const QPointF at = w.pixel(95);
    mouse(QEvent::MouseButtonPress, at);
    mouse(QEvent::MouseButtonRelease, at);
    CHECK(a.flatFrom() == 90 && a.curve()->points() == before);
    mouse(QEvent::MouseButtonPress, at);
    mouse(QEvent::MouseMove, at + QPointF(0, 40));
    mouse(QEvent::MouseButtonRelease, at + QPointF(0, 40));
    CHECK(a.flatFrom() == -1 && a.curve()->points()[95].y() < before[95].y());
    // The ★ follows the GPU; a single entry counts while no GPU was read.
    a.files(dir);
    write("config.json", R"({"auto_load_profiles":{"GPU-0":"other","GPU-9":"mine"},"max_delta_khz":300000})");
    a.uuid("GPU-9");
    CHECK(a.t.defaultProfileName() == QStringLiteral("mine"));
    a.uuid("GPU-5");
    CHECK(a.t.defaultProfileName().isEmpty());
    a.uuid(QString::fromLatin1(UUID));
    // Edits stop at the helper's own limit; a loaded offset above it is refused before the password prompt.
    a.refresh();
    a.setOffset(95, 900);
    CHECK(a.offset(95) == 300);
    a.loadProfile({{"curve_deltas", QJsonObject{{"95", 400000}}}});
    CHECK(a.offset(95) == 400);
    helperCalls.clear();
    a.apply();
    CHECK(helperCalls.isEmpty() && a.log().contains("+400 MHz"));
    a.setOffset(95, 15);
    // A profile of another GPU is not loaded; one without a VRAM lock says that the active one stays.
    a.gpuName("RTX A");
    a.loadProfile({{"gpu_name", "RTX B"}, {"curve_deltas", QJsonObject{{"95", 30000}}}});
    CHECK(a.offset(95) == 15);
    write("mem-lock", R"({"min_mhz":0,"max_mhz":14001})");
    a.loadProfile({{"gpu_name", "RTX A"}, {"curve_deltas", QJsonObject{{"95", 30000}}}});
    CHECK(a.offset(95) == 30 && a.log().contains("14001 MHz"));
    // The compensation of a profile is shown, but the measured value stays stored.
    const auto storedComp = [] {
        return QSettings(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/centurion/nvidia-state.ini",
                         QSettings::IniFormat).value("core_cap_comp_mhz").toInt();
    };
    CHECK(storedComp() == 90);
    // A cap without a compensation, named as null or not at all, is applied as it stands.
    for (const auto &profile : {QJsonObject{{"gpu_clock_cap_mhz", 2400}, {"gpu_clock_comp_mhz", QJsonValue()}}, QJsonObject{{"gpu_clock_cap_mhz", 2400}}}) {
        a.comp()->setValue(90);
        a.loadProfile(profile);
        CHECK(a.cap()->value() == 2400 && a.comp()->value() == 0 && storedComp() == 90);
    }
    a.comp()->setValue(90);
    // Save As asks before it replaces a profile and keeps its power limit.
    write("old.json", R"({"name":"old","power_limit_w":120})");
    const auto saveAs = [&](const QString &name, QMessageBox::StandardButton answer) {
        helperCalls.clear();
        QTimer::singleShot(0, [=] {
            auto *input = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
            QTimer::singleShot(100, [=] {
                if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) box->button(answer)->click();
            });
            input->setTextValue(name);
            input->accept();
        });
        a.saveAs();
    };
    const auto saved = [] { return QJsonDocument::fromJson(helperCalls.first().value("content").toString().toUtf8()).object(); };
    saveAs("old", QMessageBox::No);
    CHECK(helperCalls.isEmpty());
    saveAs("old", QMessageBox::Yes);
    CHECK(helperCalls.size() == 1 && saved().value("power_limit_w").toInt() == 120 && saved().value("gpu_name") == "RTX A");
    reply({{"ok", false}});
    a.readAgain();
    // The GPU changed while the name was typed: what was checked before is not saved.
    QTimer::singleShot(0, [&] { a.unread(); });
    saveAs("new", QMessageBox::No);
    CHECK(helperCalls.isEmpty());
    a.readAgain();
    // A Min without a Max is neither saved nor applied without a word.
    a.lockMin()->setValue(5000);
    CHECK(a.lockMax()->value() == 0);
    a.saveAs();
    a.apply();
    CHECK(helperCalls.isEmpty() && a.log().count("Min is set but Max is empty") == 2);
    a.lockMin()->setValue(0);
    // The recorded cap is what is sent again, also below 210 MHz plus the compensation.
    capRecord(250);
    a.syncCap();
    CHECK(a.cap()->value() + a.comp()->value() == 250 && storedComp() == 90);
    // Taking away the cap alone is something to apply.
    a.load(readback(), QString::fromLatin1(UUID));
    a.mem()->setValue(0);
    a.cap()->setValue(0);
    CHECK(a.draft().value("curve_deltas").toObject().isEmpty());
    a.apply();
    CHECK(helperCalls.size() == 1 && helperCalls.first().value("profile_data").toObject().value("gpu_clock_cap_mhz").isNull());
    reply({{"ok", false}});
    a.readAgain();
    write("core-cap", R"({"max_mhz":null})");
    a.syncCap();
    helperCalls.clear();
    a.apply();
    CHECK(helperCalls.isEmpty() && a.log().endsWith("No offsets to apply."));
    a.setOffset(95, 30);
    saveAs("new", QMessageBox::No);
    CHECK(helperCalls.size() == 1 && saved().value("power_limit_w").isNull() && !helperCalls.first().value("replace_existing").toBool(true));
    reply({{"ok", false}});
    return EXIT_SUCCESS;
}

// ── the undervolt planner through the tab ───────────────────────────────────
static int planning(QWidget &window, NvidiaTabTestAccess &a) {
    a.plan();
    CHECK(a.log().endsWith("Unlock editing and read the GPU curve first."));
    unlockUi(&window);
    CHECK(unlock::Manager::instance().unlocked());
    const auto original = a.curve()->points();
    const auto base = a.base();
    a.comp()->setValue(90);
    const int capBefore = a.cap()->value();
    helperCalls.clear();
    // Hold a stock clock 50 mV (ten points) lower.
    const int clock = int(base[100].y());
    int stock = 0;
    while (base[stock].y() < clock) ++stock;
    const int target = stock - 10;
    QString summary;
    bool opensAt50 = false;
    onDialog([&](QDialog *d) {
        auto *table = d->findChild<QTableWidget *>();
        d->findChild<QSpinBox *>()->setValue(clock);
        opensAt50 = table->rowCount() > 10 && table->currentRow() == 10;
        table->setCurrentCell(9, 0);
        table->setCurrentCell(10, 0);
        for (auto *l : d->findChildren<QLabel *>()) if (l->text().contains(QStringLiteral(" → ")) && l->text().endsWith("mV")) summary = l->text();
        d->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
    });
    a.plan();
    CHECK(opensAt50);
    CHECK(summary == QStringLiteral("%1 → %2 mV").arg(base[stock].x()).arg(base[target].x()));
    const auto planned = a.curve()->points();
    for (int i = target; i < 127; ++i) CHECK(planned[i].y() == clock);
    CHECK(a.flatFrom() == target && a.flatMhz() == clock && a.cap()->value() == clock && a.comp()->value() == 90);
    const auto draft = a.draft();
    CHECK(draft.value("flatten_from").toInt() == a.ids()[target] && draft.value("flatten_mhz").toInt() == clock);
    CHECK(draft.value("gpu_clock_cap_mhz").toInt() == clock && draft.value("gpu_clock_comp_mhz").toInt() == 90);
    // Opened again it stands on the draft's own row, so a crash is one row away from a safer plan.
    int row = -1, hz = 0;
    onDialog([&](QDialog *d) {
        row = d->findChild<QTableWidget *>()->currentRow();
        hz = d->findChild<QSpinBox *>()->value();
        d->reject();
    });
    a.plan();
    CHECK(row == 10 && hz == clock && a.curve()->points() == planned);
    // One Undo step restores the curve, the cap and the pending flatten; Redo brings them back.
    a.undo();
    CHECK(a.curve()->points() == original && a.cap()->value() == capBefore && a.flatFrom() == -1);
    a.redo();
    CHECK(a.curve()->points() == planned && a.cap()->value() == clock && a.flatFrom() == target);
    CHECK(helperCalls.isEmpty());  // a draft only
    a.undo();

    // Stale plan: a new readback, another draft or a lock while the dialog is open.
    for (int change = 0; change < 3; ++change) {
        onDialog([&](QDialog *d) {
            if (change == 0) a.load(readback(15), QString::fromLatin1(UUID));
            if (change == 1) a.setOffset(60, 15);
            if (change == 2) unlock::Manager::instance().lock(false);
            d->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        a.plan();
        if (change == 2) {
            if (pendingOp == QStringLiteral("lock")) reply({{"ok", true}, {"locked", true}});
            unlockUi(&window);
        }
        CHECK(a.log().endsWith("Curve changed. Open the planner again."));
        CHECK(a.flatFrom() == -1);
        a.load(readback(), QString::fromLatin1(UUID));
        CHECK(a.curve()->points() == original);
    }
    a.curve()->clearSelection();
    return EXIT_SUCCESS;
}

// ── what tests showed, in the planner and in the profile list ───────────────
static int planningWithTests(NvidiaTabTestAccess &a) {
    a.gpuName(QStringLiteral("NVIDIA RTX A"));
    a.history(dir + QStringLiteral("/no-journal"));
    a.files(dir);
    const auto base = a.base();
    const int clock = int(base[100].y());
    int stock = 0;
    while (base[stock].y() < clock) ++stock;
    const auto button = [](QDialog *d, const char *text) {
        for (auto *b : d->findChildren<QPushButton *>()) if (b->text() == QLatin1String(text)) return b;
        return static_cast<QPushButton *>(nullptr);
    };
    // The draft a plan of `row` steps of 5 mV leaves behind: what the helper would write and a test would record.
    const auto draftOf = [&](int row, int top) {
        onDialog([&, row, top](QDialog *d) {
            d->findChild<QSpinBox *>()->setValue(clock);
            d->findChild<QComboBox *>()->setCurrentIndex(top);
            d->findChild<QTableWidget *>()->setCurrentCell(row, 0);
            d->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        a.plan();
        const auto draft = a.draft();
        if (top == 1) {  // boost on: stock again above the held clock, no flat top and no cap for it
            const auto points = a.curve()->points();
            if (points.last().y() != base.last().y() || points[stock - row].y() != clock || a.flatFrom() != -1) return QJsonObject();
        }
        a.undo();
        return draft;
    };
    CHECK(!draftOf(10, 1).isEmpty());
    const auto good = draftOf(10, 0), bad = draftOf(15, 0);
    const QJsonObject readback{{"memory", 0}, {"power_mw", 150000}, {"mem_lock", QJsonObject{{"range", QJsonValue()}}}};
    a.identity(readback);
    const auto observed = [&](QJsonObject values) {
        const auto curve = uvplan::curveOf(values, base, a.pointIds());
        if (!curve) return values;
        QJsonArray points;
        for (int i = 0; i < base.size(); ++i)
            points.append(QJsonArray{a.pointIds().at(i), qRound(base[i].x() * 1000), qRound(base[i].y() * 1000),
                                     qRound(curve->at(i).y() * 1000), qRound((curve->at(i).y() - base[i].y()) * 1000)});
        auto seen = readback;
        seen["device"] = a.device();
        seen["points"] = points;
        values["observed"] = seen;
        return values;
    };
    const auto record = [&](const QString &verdict, const QJsonObject &curve, qint64 t) {
        // A complete mix: only that counts in favour of a curve.
        const auto load = [](double gpu) { return QJsonObject{{"passes", 100}, {"gpu_s", gpu}, {"errors", 0}}; };
        return QJsonObject{{"mode", "core"}, {"device", "RTX A"}, {"pci", "0000:01:00.0"}, {"verdict", verdict}, {"seconds", 600}, {"t", t},
                           {"requested_seconds", 600}, {"curve_unchanged", true}, {"curve", "custom"}, {"suite", 3},
                           {"test_load", "mix"}, {"active_s", 600}, {"kernel_log", true}, {"curve_journal_verified", true},
                           {"submissions", QJsonObject{{"timing", "gpu"}, {"timing_invalid", 0}, {"coverage_complete", true}}},
                           {"test_loads", QJsonObject{{"classic", load(350)}, {"exact", load(55)}, {"droop", load(110)}, {"step", load(40)}}},
                           {"curve_values", observed(curve)}, {"errors", verdict == QLatin1String("fail") ? 3 : 0}};
    };
    QDir(dir).mkpath(QStringLiteral("centurion"));
    write("centurion/gpustress.json", QJsonDocument(QJsonArray{record("pass", good, 1000), record("fail", bad, 2000)}).toJson());

    QStringList cells;
    int start = -1, chosen = -1, goals = 0;
    QString said;
    bool testKey = true;
    onDialog([&](QDialog *d) {
        auto *table = d->findChild<QTableWidget *>();
        d->findChild<QSpinBox *>()->setValue(clock);
        for (int row : {0, 5, 10, 12, 15, 20}) cells << table->item(row, 4)->text();
        table->setCurrentCell(3, 0);
        start = table->currentRow();
        if (auto *key = button(d, "Choose it")) key->click();
        chosen = table->currentRow();
        for (auto *w : d->findChildren<QFrame *>("healthCard")) if (w->accessibleName().contains("passed, ")) said = w->accessibleName();
        for (const char *goal : {"Full speed", "Balanced", "Cool and quiet"})
            if (auto *key = button(d, goal)) {
                key->click();
                goals += key->isChecked() && d->findChild<QSpinBox *>()->value() == key->property("mhz").toInt();
            }
        testKey = button(d, "Open GPU test");
        d->reject();
    });
    a.plan();
    CHECK(cells == QStringList({"✓", "✓", "✓ 10 min", "—", "✗ failed", "✗ expected"}));
    CHECK(start == 3 && chosen > 10 && chosen < 15);
    CHECK(said.contains(QStringLiteral("%1 mV passed, %2 mV failed").arg(base[stock - 10].x()).arg(base[stock - 15].x())));
    CHECK(goals == 3 && !testKey);

    // A curve in use that no test has seen: the planner asks for the test first and opens it.
    QFile boot(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    CHECK(boot.open(QIODevice::ReadOnly));
    write("journal", QJsonDocument(QJsonObject{{"t", 3000}, {"boot", QString::fromLatin1(boot.readAll()).trimmed()}, {"kind", "gpu_curve"},
                                               {"state", "custom"}, {"fp", "0123abcd"}, {"values", observed(draftOf(12, 0))}}).toJson(QJsonDocument::Compact) + '\n');
    a.history(dir + QStringLiteral("/journal"));
    int opened = 0;
    const auto link = QObject::connect(a.tab(), &NvidiaTab::gpuTestRequested, a.tab(), [&] { ++opened; });
    const auto before = a.curve()->points();
    onDialog([&](QDialog *d) {
        d->findChild<QSpinBox *>()->setValue(clock);
        cells = {d->findChild<QTableWidget *>()->item(12, 4)->text()};
        if (auto *key = button(d, "Open GPU test")) key->click();
        else d->reject();
    });
    a.plan();
    CHECK(opened == 1 && cells.first() == "in use now" && a.curve()->points() == before);
    // It passed: that settles it, unless the pass is of an older core test (history only, audit NV-37).
    for (const bool today : {false, true}) {
        auto passed = record("pass", draftOf(12, 0), 4000);
        if (!today) passed.remove("suite");
        write("centurion/gpustress.json", QJsonDocument(QJsonArray{passed}).toJson());
        bool again = today;
        QString tip;
        onDialog([&](QDialog *d) {
            d->findChild<QSpinBox *>()->setValue(clock);
            again = button(d, "Open GPU test") != nullptr;
            tip = d->findChild<QTableWidget *>()->item(12, 4)->toolTip();
            d->reject();
        });
        a.plan();
        CHECK(again == !today);
    }
    QObject::disconnect(link);
    write("centurion/gpustress.json", QJsonDocument(QJsonArray{record("pass", good, 1000), record("fail", bad, 2000)}).toJson());
    a.history(dir + QStringLiteral("/no-journal"));

    // Saved profiles carry the result in the Experimental look.
    // Only a profile saved for this card (gpu_uuid) is compared with its test results.
    const auto save = [&](const char *name, QJsonObject o) { o["gpu_uuid"] = a.device().value("uuid"); write(name, QJsonDocument(o).toJson()); };
    save("tested.json", good);
    save("failed.json", bad);
    save("between.json", draftOf(12, 0));
    a.refresh();
    const bool marks = theme::experimentalEnabled();
    if (marks) CHECK(waitFor([&] { return a.profile("tested").contains(QStringLiteral("·")); }, 3000));  // compared off the GUI thread
    CHECK(a.profile("tested").endsWith(marks ? "tested · pass evidence" : "tested"));
    CHECK(a.profile("failed").endsWith(marks ? "failed · failure evidence" : "failed"));
    CHECK(a.profile("between").endsWith("between"));
    for (const char *name : {"tested.json", "failed.json", "between.json", "centurion/gpustress.json", "journal"}) QFile::remove(dir + '/' + name);
    a.refresh();
    return EXIT_SUCCESS;
}

// ── #2 / #21 / #22 / #23 / #6 VfCurveWidget ───────────────────────────────
static int widget() {
    VfCurveWidget curve;
    VfCurveWidgetTestAccess w{curve};
    curve.setToolTip(QStringLiteral("usage help"));
    curve.resize(1200, 520);
    QVector<QPointF> base, draft;
    for (int i = 0; i < 127; ++i) base.append(QPointF(450 + 5 * i, baseMhz(i)));
    draft = base;
    for (int i = 90; i < 127; ++i) draft[i].setY(2400);
    auto read = base;
    read[100].setY(read[100].y() - 15);
    curve.setReferenceCurves(base, read);
    curve.setPoints(draft);
    curve.fitAxes();
    curve.show();
    CHECK(waitFor([&] { return curve.isVisible(); }, 2000));
    const auto paint = [&] { (void)curve.grab(); };  // paints through paintEvent, offscreen too
    paint();
    const qint64 first = w.background();
    CHECK(first);
    // A re-read curve with fewer points ends a drag: the point under the pointer may be gone.
    {
        VfCurveWidget dragged;
        VfCurveWidgetTestAccess d{dragged};
        dragged.resize(900, 420);
        dragged.setPoints(base);
        dragged.fitAxes();
        dragged.show();
        (void)dragged.grab();
        for (const int left : {40, 0}) {
            dragged.setPoints(base);
            const QPointF at = d.pixel(120);
            d.select(120, 120);  // a press on a selected point starts the drag
            const auto mouse = [&](QEvent::Type type, QPointF pos, Qt::MouseButton button, Qt::MouseButtons held) {
                QMouseEvent e(type, pos, dragged.mapToGlobal(pos), button, held, Qt::NoModifier);
                QApplication::sendEvent(&dragged, &e);
            };
            mouse(QEvent::MouseButtonPress, at, Qt::LeftButton, Qt::LeftButton);
            CHECK(d.dragging());
            const auto fewer = base.first(left);
            dragged.setPoints(fewer);
            CHECK(!d.dragging());
            mouse(QEvent::MouseMove, at - QPointF(0, 30), Qt::NoButton, Qt::LeftButton);
            mouse(QEvent::MouseButtonRelease, at - QPointF(0, 30), Qt::LeftButton, Qt::NoButton);
            CHECK(dragged.points() == fewer);
            (void)dragged.grab();
        }
    }
    // Same size, live marker, hover: the static layer stays.
    paint();
    curve.setLivePoints({QPointF(900, 2265)});
    paint();
    CHECK(w.background() == first);
    // Grab: one ring, two dashed guides and both axis tags.
    const QImage marked = curve.grab().toImage();
    curve.setLivePoints({QPointF(950, 2400)});
    paint();
    curve.setLivePoints({});
    paint();
    CHECK(w.background() == first);
    const QImage clean = curve.grab().toImage();
    curve.setLivePoints({});
    QImage fresh = (curve.update(), curve.grab().toImage());
    CHECK(clean == fresh && marked != clean);  // no trace left behind
    // Partial repaints cover the old and the new marker: nothing is left behind.
    PaintRegions regions;
    curve.installEventFilter(&regions);
    settle(50);
    for (const QPointF v : {QPointF(452, 215), QPointF(900, 2265), QPointF(1078, 2400), QPointF(700, 1800)}) {
        const auto previous = w.live();
        regions.seen = {};
        curve.setLivePoints({v});
        settle(50);
        CHECK((w.marker(v) - regions.seen).isEmpty());
        if (!previous.isEmpty()) CHECK((w.marker(previous.first()) - regions.seen).isEmpty());
    }
    const QPointF last = w.live().first();
    regions.seen = {};
    curve.setLivePoints({});
    settle(50);
    CHECK((w.marker(last) - regions.seen).isEmpty());
    curve.removeEventFilter(&regions);
    // Above the visible range: the axis grows to show a measured clock.
    curve.setLivePoints({QPointF(900, 3200)});
    paint();
    CHECK(w.background() != first);
    curve.setLivePoints({});
    // Resize, zoom, pan, references, font, DPR changes repaint the layer.
    qint64 key = (paint(), w.background());
    curve.resize(900, 400);
    paint();
    CHECK(w.background() != key);
    key = w.background();
    curve.setZoom(2.0);
    paint();
    CHECK(w.background() != key);
    key = w.background();
    curve.setPan(0.8);
    paint();
    CHECK(w.background() != key);
    key = w.background();
    curve.setReferenceVisibility(true, false);
    paint();
    CHECK(w.background() != key);
    key = w.background();
    QFont font = curve.font();
    font.setPointSizeF(font.pointSizeF() + 2);
    curve.setFont(font);
    paint();
    CHECK(w.background() != key);
    key = w.background();
    theme::saveColorNavIcons(!theme::colorNavIcons());  // any theme revision (isolated settings)
    paint();
    CHECK(w.background() != key);
    key = w.background();
    paint();
    CHECK(w.background() == key);
    curve.hide();
    CHECK(!w.background());  // released while hidden
    curve.show();
    curve.fitAxes();
    paint();
    CHECK(w.background());

    // #22 tooltips: point details, usage help elsewhere.
    QToolTip::hideText();
    const auto tipAt = [&](QPointF value) {
        QToolTip::hideText();
        const QRectF r = curve.rect();
        Q_UNUSED(r);
        // Find the pixel of the value through hit testing along the widget.
        for (int x = 0; x < curve.width(); ++x) for (int y = 0; y < curve.height(); y += 2) {
            QHelpEvent help(QEvent::ToolTip, QPoint(x, y), curve.mapToGlobal(QPoint(x, y)));
            QApplication::sendEvent(&curve, &help);
            if (QToolTip::isVisible() && QToolTip::text().startsWith(QStringLiteral("#%1 ").arg(int((value.x() - 450) / 5))))
                return QToolTip::text();
        }
        return QString();
    };
    if (theme::experimentalEnabled()) {
        // The bubble beside the point says it all: no tooltip opens over it.
        CHECK(tipAt(draft[100]).isEmpty());
        CHECK(w.notes(100) == QStringList({QStringLiteral("Base 2415 MHz · offset -15 MHz"),
                                           QStringLiteral("Last read 2400 MHz · difference 0 MHz")}));
        CHECK(w.notes(0).first() == QStringLiteral("Base 210 MHz · offset 0 MHz"));
    } else {
        const auto tip = tipAt(draft[100]);
        CHECK(tip == QStringLiteral("#100 · 950 mV · draft 2400 MHz\nBase 2415 MHz · offset -15 MHz\nLast read 2400 MHz · difference 0 MHz"));
        CHECK(tipAt(draft[0]).startsWith("#0 · 450 mV · draft 210 MHz\nBase 210 MHz · offset 0 MHz"));
        CHECK(tipAt(draft[126]).startsWith("#126 · 1080 mV · draft 2400 MHz"));
    }
    QToolTip::hideText();
    QHelpEvent empty(QEvent::ToolTip, QPoint(3, 3), curve.mapToGlobal(QPoint(3, 3)));
    QApplication::sendEvent(&curve, &empty);
    CHECK(QToolTip::text() == QStringLiteral("usage help"));

    // #6 anomaly flags appear and clear with the draft.
    curve.setAnalysis(true);
    auto bumped = draft;
    bumped[50].setY(bumped[49].y() - 40);
    curve.setPoints(bumped);
    CHECK(w.anomaly(50) == QStringLiteral("Frequency reversal"));
    CHECK(w.anomaly(90) == QStringLiteral("Sharp offset transition") || w.anomaly(89) == QStringLiteral("Sharp offset transition"));
    curve.setPoints(base);
    for (int i = 0; i < 127; ++i) CHECK(w.anomaly(i).isEmpty());

    // #23 ↑/↓ 1, Ctrl 5, Shift 15 MHz, for one or many points.
    QList<int> shifts;
    QObject::connect(&curve, &VfCurveWidget::selectionShifted, [&](int d) { shifts.append(d); });
    const auto key_ = [&](int k, Qt::KeyboardModifiers m) {
        QKeyEvent press(QEvent::KeyPress, k, m);
        QApplication::sendEvent(&curve, &press);
    };
    key_(Qt::Key_Up, Qt::NoModifier);  // nothing selected
    CHECK(shifts.isEmpty());
    w.select(40, 40);
    key_(Qt::Key_Up, Qt::NoModifier);
    key_(Qt::Key_Down, Qt::NoModifier);
    key_(Qt::Key_Up, Qt::ControlModifier);
    key_(Qt::Key_Down, Qt::ControlModifier);
    key_(Qt::Key_Up, Qt::ShiftModifier);
    key_(Qt::Key_Down, Qt::ShiftModifier);
    key_(Qt::Key_Up, Qt::ShiftModifier | Qt::ControlModifier);
    w.select(40, 60);
    key_(Qt::Key_Up, Qt::ControlModifier);
    CHECK((shifts == QList<int>{1, -1, 5, -5, 15, -15, 15, 5}));
    CHECK(curve.selection().size() == 21);
    return EXIT_SUCCESS;
}

// ── the readouts under the graph change every second: the graph and the keys beside them stay where they are ──
static int steady(QWidget &window, NvidiaTab &tab, NvidiaTabTestAccess &a) {
    // An idle card: 28 points share 180 MHz, which gives the longest readout.
    QJsonArray points = readback();
    for (int i = 0; i < 28; ++i) {
        QJsonObject point = points.at(i).toObject();
        point["freq_kHz"] = point["base_kHz"] = 180000;
        points[i] = point;
    }
    a.load(points, QString::fromLatin1(UUID));
    a.tools({});  // estimates only
    a.live()->setChecked(true);
    CHECK(a.live()->isChecked());
    int moved = 0, worst = 0;
    for (int width = 1000; width <= 2000; width += 10) {
        window.resize(width, 1000);
        tab.resize(window.size());
        a.showClock(0);
        a.showProbe({});
        // Folding rows take several passes; the starting point is the page at rest.
        QRect rest;
        int calm = 0;
        CHECK(waitFor([&] { calm = std::exchange(rest, a.curve()->geometry()) == rest ? calm + 1 : 0; return calm > 3; }, 2000));
        const QRect graph = a.curve()->geometry();
        const QPoint key = a.live()->mapTo(&tab, QPoint());
        bool still = true;
        for (const unsigned mhz : {180u, 1500u, 5000u, 180u}) for (const char *probe : {"", "Possible stretching · gap 12.5%"}) {
            a.showClock(mhz);
            a.showProbe(QString::fromUtf8(probe));
            settle(0);
            QCoreApplication::processEvents();
            still = still && a.curve()->geometry() == graph && a.live()->mapTo(&tab, QPoint()) == key;
            worst = std::max(worst, std::abs(a.curve()->height() - graph.height()));
            // Each readout keeps to its own place.
            const auto place = [&](QWidget *w) { return QRect(w->mapTo(&tab, QPoint()), w->size()); };
            CHECK(!place(a.liveLabel()).intersects(place(a.probeLabel())));
            CHECK(!place(a.liveLabel()).intersects(place(a.probeButton())));
        }
        if (!still) { ++moved; std::fprintf(stderr, "the graph moves at width %d\n", width); }
    }
    // The selected point's values are whole at every width, in the language that is on.
    a.load(readback(), QString::fromLatin1(UUID));
    a.curve()->selectAll();
    a.setOffset(0, -120);
    for (int width = 900; width <= 1440; width += 6) {
        window.resize(width, 852);
        tab.resize(window.size());
        settle(0);
        for (int i = 0; i < 4; ++i) QCoreApplication::processEvents();
        for (const QLabel *fact : a.facts()) if (fact->width() < fact->sizeHint().width()) {
            std::fprintf(stderr, "\"%s\" is cut at width %d\n", qPrintable(fact->text()), width);
            return EXIT_FAILURE;
        }
    }
    // The readings leave the graph its place: two rows of tiles, also in the smallest window and after a sleeping card.
    for (const int width : {880, 1100, 1300}) {
        window.resize(width, 852);
        tab.resize(window.size());
        settle(50);
        QSet<int> rows;
        for (const auto *tile : tab.findChildren<QFrame *>(QStringLiteral("telemetryReading"))) rows.insert(tile->mapTo(&tab, QPoint()).y());
        if (rows.size() != 2) { std::fprintf(stderr, "%d rows of readings at width %d\n", int(rows.size()), width); return EXIT_FAILURE; }
    }
    if (const QString shot = qEnvironmentVariable("CENTURION_TEST_SHOT"); !shot.isEmpty()) {
        window.resize(1726, 1040);
        tab.resize(window.size());
        a.showProbe({});
        a.showClock(180);
        settle(50);
        tab.grab().save(shot);
    }
    if (moved) std::fprintf(stderr, "%d widths, by up to %d px\n", moved, worst);
    CHECK(moved == 0);
    return EXIT_SUCCESS;
}

// ── editing the draft: what a hand does on the graph and in the boxes ──
struct Hand {
    QWidget *w;
    QPointF at{};
    void send(QEvent::Type type, Qt::MouseButton button, Qt::MouseButtons held, Qt::KeyboardModifiers keys = {}) {
        QMouseEvent e(type, at, w->mapToGlobal(at), button, held, keys);
        QApplication::sendEvent(w, &e);
    }
    void press(QPointF p, Qt::KeyboardModifiers keys = {}) { at = p; send(QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton, keys); }
    void move(double dx, double dy) { at += QPointF(dx, dy); send(QEvent::MouseMove, Qt::NoButton, Qt::LeftButton); }
    void release() { send(QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton); }
    void click(QPointF p, Qt::KeyboardModifiers keys = {}) { press(p, keys); release(); }
    void wheel(int delta) {
        QWheelEvent e(at, w->mapToGlobal(at), {}, {0, delta}, Qt::LeftButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(w, &e);
    }
};
static void typeKey(QWidget *w, int key, const QString &text = {}, Qt::KeyboardModifiers keys = {}) {
    QKeyEvent e(QEvent::KeyPress, key, keys, text);
    QApplication::sendEvent(w, &e);
}

static int editing(QWidget &window, NvidiaTab &tab, NvidiaTabTestAccess &a) {
    auto *curve = a.curve();
    VfCurveWidgetTestAccess w{*curve};
    Hand hand{curve};
    a.tools({});
    a.live()->setChecked(false);
    window.resize(1480, 900);
    tab.resize(window.size());
    unlockUi(&window);
    settle(100);
    CHECK(curve->isEnabled());
    const auto fresh = [&] {
        a.cap()->setValue(0);
        for (auto *box : {a.mem(), a.lockMin(), a.lockMax()}) box->setValue(0);
        for (int i = 0; i < 2; ++i) a.load(readback(), QString::fromLatin1(UUID));  // the second one knows the card
        curve->clearSelection();
        curve->fitAxes();
        settle(10);
    };
    const auto offsets = [&] { QList<int> out; for (int i = 0; i < 127; ++i) out << a.offset(i); return out; };
    const QList<int> none(127, 0);
    const auto shown = [&](int i) { return int(curve->points()[i].y()) - int(a.base()[i].y()); };
    const auto reads = [] {
        return std::count_if(helperCalls.cbegin(), helperCalls.cend(), [](const QJsonObject &c) { return c.value("op") == QStringLiteral("read_gpu_curve"); });
    };
    const auto key = [&](const char *text) {
        const auto keys = tab.findChildren<QPushButton *>();
        return *std::find_if(keys.cbegin(), keys.cend(), [&](auto *k) { return k->text() == QLatin1String(text); });
    };
    const QPointF empty(w.plot().left() + 60, w.plot().top() + 40);

    const std::pair<const char *, std::function<int()>> cases[]{
        {"a click beside the centre of a selected point moves nothing", [&] {
            for (const double beside : {-12., -6., 6., 12.}) {
                fresh();
                hand.click(w.pixel(60));
                hand.press(w.pixel(60) + QPointF(0, beside));
                hand.move(1, 1);
                hand.release();
                CHECK(offsets() == none && a.undoSteps() == 0);
            }
            return EXIT_SUCCESS;
        }},
        {"a dragged point moves as far as the mouse", [&] {
            for (const double beside : {-12., 0., 12.}) {
                fresh();
                hand.click(w.pixel(60));
                hand.press(w.pixel(60) + QPointF(0, beside));
                const double step = w.mhzPerPx();
                hand.move(0, -10);
                hand.move(0, -10);
                CHECK(std::abs(shown(60) - 20 * step) <= 1);
                hand.release();
                CHECK(std::abs(a.offset(60) - 20 * step) <= 1 && a.undoSteps() == 1);
            }
            return EXIT_SUCCESS;
        }},
        {"the wheel and the keys leave a drag alone", [&] {
            fresh();
            curve->selectAll();
            const double step = w.mhzPerPx();
            hand.press(empty);
            hand.move(0, 5);
            hand.wheel(120);
            for (const int k : {Qt::Key_Plus, Qt::Key_0, Qt::Key_Up, Qt::Key_Right}) typeKey(curve, k);
            hand.move(0, 5);
            hand.release();
            CHECK(std::abs(a.offset(60) + 10 * step) <= 1 && curve->zoom() == 1);
            return EXIT_SUCCESS;
        }},
        {"Esc takes a drag back", [&] {
            fresh();
            curve->selectAll();
            hand.press(empty);
            hand.move(0, 30);
            CHECK(a.offset(60) != 0);
            typeKey(curve, Qt::Key_Escape);
            hand.move(0, 5);
            hand.release();
            CHECK(offsets() == none && !w.dragging());
            hand.click(w.pixel(60));
            hand.press(w.pixel(60));
            hand.move(0, 30);
            CHECK(shown(60) != 0);
            typeKey(curve, Qt::Key_Escape);
            hand.release();
            CHECK(offsets() == none && shown(60) == 0);
            return EXIT_SUCCESS;
        }},
        {"a raised point can be dragged further up", [&] {
            fresh();
            a.core()->setValue(400);
            hand.click(w.pixel(126));
            hand.press(w.pixel(126));
            hand.move(0, -5);
            hand.release();
            CHECK(a.offset(126) > 400);
            return EXIT_SUCCESS;
        }},
        {"a dragged point stops at the limit it will get", [&] {
            fresh();
            hand.click(w.pixel(60));
            hand.press(w.pixel(60));
            hand.move(0, -900 / w.mhzPerPx());
            CHECK(shown(60) == 500);
            hand.release();
            CHECK(a.offset(60) == 500 && shown(60) == 500);
            return EXIT_SUCCESS;
        }},
        {"the whole curve against a limit and back is where it was", [&] {
            for (const double way : {1., -1.}) {
                fresh();
                a.setOffset(50, -30);
                const auto before = offsets();
                curve->selectAll();
                const double far = way * 700 / w.mhzPerPx();
                hand.press(way > 0 ? empty : QPointF(empty.x(), w.plot().bottom() - 60));
                for (int i = 0; i < 10; ++i) hand.move(0, far / 10);
                CHECK(offsets() != before);
                for (int i = 0; i < 10; ++i) hand.move(0, -far / 10);
                hand.release();
                CHECK(offsets() == before);
            }
            return EXIT_SUCCESS;
        }},
        {"one drag of the whole curve is one undo step", [&] {
            fresh();
            hand.click(w.pixel(50));
            a.point()->setValue(-30);
            const auto first = offsets();
            curve->selectAll();
            hand.press(empty);
            for (int i = 0; i < 40; ++i) hand.move(0, 1);
            hand.release();
            CHECK(offsets() != first);
            const auto dragged = offsets();
            a.undo();
            CHECK(offsets() == first);
            a.redo();
            CHECK(offsets() == dragged);
            a.undo();
            a.undo();
            CHECK(offsets() == none);
            return EXIT_SUCCESS;
        }},
        {"a typed offset is one undo step", [&] {
            fresh();
            hand.click(w.pixel(50));
            auto *line = a.point()->findChild<QLineEdit *>();
            line->clear();
            for (const QChar c : QStringLiteral("-150")) typeKey(line, 0, QString(c));
            typeKey(line, Qt::Key_Return);
            CHECK(a.offset(50) == -150 && a.undoSteps() == 1);
            return EXIT_SUCCESS;
        }},
        {"an arrow moves several points by one step, a typed number sets them all", [&] {
            fresh();
            const QList<int> own{100, 0, -50};
            for (int i = 0; i < 3; ++i) a.setOffset(60 + i, own[i]);
            w.select(60, 62);
            const int first = a.point()->value();
            a.point()->stepUp();
            for (int i = 0; i < 3; ++i) CHECK(a.offset(60 + i) == own[i] + 1);
            CHECK(a.point()->value() == first + 1 && a.undoSteps() == 1);
            a.point()->stepBy(-10);
            for (int i = 0; i < 3; ++i) CHECK(a.offset(60 + i) == own[i] - 9);
            a.undo();
            a.undo();
            for (int i = 0; i < 3; ++i) CHECK(a.offset(60 + i) == own[i]);
            auto *line = a.point()->findChild<QLineEdit *>();
            line->clear();
            for (const QChar c : QStringLiteral("-30")) typeKey(line, 0, QString(c));
            typeKey(line, Qt::Key_Return);
            for (int i = 0; i < 3; ++i) CHECK(a.offset(60 + i) == -30);
            CHECK(a.offset(59) == 0 && a.offset(63) == 0);
            return EXIT_SUCCESS;
        }},
        {"one of several selected points takes the others along", [&] {
            fresh();
            a.setOffset(61, -40);
            w.select(60, 62);
            const auto before = offsets();
            hand.press(w.pixel(61));
            hand.release();
            CHECK(offsets() == before && curve->selection().size() == 3);  // a click alone
            const double step = w.mhzPerPx();
            hand.press(w.pixel(61));
            hand.move(0, 10);
            hand.move(0, 10);
            hand.release();
            const int moved = a.offset(60);
            CHECK(std::abs(moved + 20 * step) <= 1 && a.offset(61) == moved - 40 && a.offset(62) == moved);
            CHECK(a.offset(59) == 0 && a.offset(63) == 0 && a.undoSteps() == 1);
            a.undo();
            CHECK(offsets() == before);
            return EXIT_SUCCESS;
        }},
        {"a locked page shows the curve and changes nothing", [&] {
            fresh();
            a.setOffset(60, -40);
            const auto before = offsets();
            auto &lock = unlock::Manager::instance();
            lock.lock(false);
            if (pendingOp == QStringLiteral("lock")) reply({{"ok", true}, {"locked", true}});
            CHECK(!lock.unlocked() && curve->isEnabled() && !key("Reset Graph")->isEnabled());
            hand.click(w.pixel(60));
            CHECK(curve->selection() == QSet<int>{60} && !a.point()->isEnabled());
            hand.press(w.pixel(60));
            hand.move(0, 30);
            hand.release();
            typeKey(curve, Qt::Key_Up);
            curve->selectAll();
            hand.press(empty);
            hand.move(0, 30);
            hand.release();
            CHECK(offsets() == before && a.undoSteps() == 0);
            for (int i = 0; i < 127; ++i) CHECK(shown(i) == a.offset(i));
            hand.wheel(120);
            CHECK(curve->zoom() > 1);
            unlockUi(&window);
            CHECK(lock.unlocked() && key("Reset Graph")->isEnabled() && offsets() == before);
            return EXIT_SUCCESS;
        }},
        {"a saved profile that is not approved asks for the PIN", [&] {
            fresh();
            auto &lock = unlock::Manager::instance();
            lock.lock(false);
            if (pendingOp == QStringLiteral("lock")) reply({{"ok", true}, {"locked", true}});
            QComboBox *saved = nullptr;
            for (auto *box : window.findChildren<QComboBox *>()) if (box->toolTip() == QStringLiteral("✓ Saved profile")) saved = box;
            CHECK(saved && !lock.unlocked());
            saved->addItem("Saved", "Saved");
            saved->setCurrentIndex(saved->findData("Saved"));
            helperCalls.clear();
            key("Apply Profile")->click();
            // Approved or not is root's answer. Approved: applied while locked, without the PIN.
            CHECK(pendingOp == QStringLiteral("apply_named_profile") && !lock.unlocked());
            reply({{"ok", false}, {"locked", true}, {"error", "locked"}});
            CHECK(waitFor([] { return pendingOp == QStringLiteral("pin_status"); }, 2000));
            unlockUi(&window);
            CHECK(lock.unlocked() && waitFor([] { return pendingOp == QStringLiteral("apply_named_profile"); }, 2000));
            reply({{"ok", false}, {"error", "not here"}});
            return EXIT_SUCCESS;
        }},
        {"a curve dragged up is in the frame after the release", [&] {
            fresh();
            curve->selectAll();
            hand.press(QPointF(empty.x(), w.plot().bottom() - 60));
            for (int i = 0; i < 10; ++i) hand.move(0, -50 / w.mhzPerPx());
            hand.release();
            CHECK(a.offset(126) == 500 && curve->points()[126].y() < w.top());
            return EXIT_SUCCESS;
        }},
        {"Reset Graph also takes back the limits", [&] {
            fresh();
            a.flat()->setValue(60);
            typeKey(a.flat()->findChild<QLineEdit *>(), Qt::Key_Return);
            CHECK(a.flatFrom() == 60 && a.cap()->value() == 1815);
            a.mem()->setValue(1000);
            a.lockMax()->setValue(9000);
            key("Reset Graph")->click();
            CHECK(!a.unsaved() && offsets() == none && a.flatFrom() < 0);
            CHECK(a.draft().value("gpu_clock_cap_mhz").isNull() && a.mem()->value() == 0 && a.lockMax()->value() == 0);
            return EXIT_SUCCESS;
        }},
        {"a drag that is cut off leaves the graph as the draft is", [&] {
            bool lit = true;  // a read nobody pressed does not grey the graph out for its moment
            const std::function<void()> cuts[]{
                [&] { tab.curveWrittenByScene(); lit &= curve->isEnabled(); if (pendingReply) reply({{"ok", false}}); },
                [&] { tab.setEnabled(false); tab.setEnabled(true); },
                [&] { curve->hide(); curve->show(); }};
            for (int c = 0; c < 3; ++c) for (const bool whole : {false, true}) {
                fresh();
                if (whole) curve->selectAll(); else hand.click(w.pixel(60));
                hand.press(whole ? empty : w.pixel(60));
                hand.move(0, 40);
                CHECK(shown(60) < 0);
                cuts[c]();
                a.readAgain();
                CHECK(w.dragging() == (whole && !c));  // a scene does not touch the half-edited curve: that drag goes on
                CHECK(lit);
                hand.move(0, 10);
                hand.release();
                for (int i = 0; i < 127; ++i) CHECK(shown(i) == a.offset(i));
            }
            return EXIT_SUCCESS;
        }},
        {"limits written on their own are no unsaved edit", [&] {
            fresh();
            a.lockMax()->setValue(9000);
            CHECK(a.unsaved());
            a.lock();
            CHECK(pendingOp == QStringLiteral("set_vram_memlock"));
            reply({{"ok", true}});
            CHECK(!a.unsaved());
            a.cap()->setValue(1800);
            key("Cap")->click();
            reply({{"ok", true}});
            CHECK(!a.unsaved());
            // An edit that was not written stays one.
            a.mem()->setValue(500);
            key("Uncap")->click();
            reply({{"ok", true}});
            CHECK(a.cap()->value() < 210 && a.unsaved());
            a.mem()->setValue(0);
            CHECK(!a.unsaved());
            return EXIT_SUCCESS;
        }},
        {"another operation leaves the undo steps", [&] {
            fresh();
            hand.click(w.pixel(50));
            a.point()->setValue(-30);
            a.helper("set_powermizer");
            reply({{"ok", false}});
            a.readAgain();
            CHECK(a.undoSteps() == 1);
            a.undo();
            CHECK(offsets() == none);
            return EXIT_SUCCESS;
        }},
        {"a scene's change during an operation is read afterwards", [&] {
            fresh();
            const auto before = reads();
            a.helper("set_powermizer");
            tab.curveWrittenByScene();
            CHECK(reads() == before);
            reply({{"ok", true}});
            CHECK(reads() == before + 1);
            reply({{"ok", false}});
            CHECK(!pendingReply);  // once
            a.readAgain();
            return EXIT_SUCCESS;
        }},
        {"the same curve read again keeps the view and the selection", [&] {
            fresh();
            curve->setZoom(4);
            curve->setPan(0.7);
            w.select(60, 64);
            a.load(readback(15), QString::fromLatin1(UUID));
            CHECK(std::abs(curve->zoom() - 4) < 1e-6 && std::abs(curve->pan() - 0.7) < 1e-6);
            CHECK(curve->selection() == QSet<int>({60, 61, 62, 63, 64}) && a.point()->isEnabled());
            auto other = readback();
            other.removeLast();
            a.load(other, QString::fromLatin1(UUID));
            CHECK(curve->zoom() == 1 && curve->selection().isEmpty());
            return EXIT_SUCCESS;
        }},
        {"live marks leave the zoom alone", [&] {
            fresh();
            curve->setZoom(6);
            curve->setPan(1);
            curve->setLivePoints({QPointF(1050, 2745)});
            curve->setLivePoints({});
            curve->setLivePoints({QPointF(500, 1000)});
            CHECK(std::abs(curve->zoom() - 6) < 1e-6);
            curve->setLivePoints({});
            return EXIT_SUCCESS;
        }},
        {"live marks leave nothing of the picture before", [&] {
            fresh();
            hand.click(w.pixel(60));
            QEvent leave(QEvent::Leave);
            QApplication::sendEvent(curve, &leave);
            settle(30);
            const auto picture = [&] {
                QImage out(curve->size(), QImage::Format_RGB32);
                out.fill(Qt::black);
                curve->render(&out, {}, {}, {});
                return out;
            };
            PaintRegions painted;
            QImage screen = picture();
            const QVector<QPointF> marks[]{{QPointF(1050, 2745)}, {QPointF(700, 1000)}, {QPointF(702, 1020)}, {QPointF(704, 1045)}, {QPointF(480, 1070)}, {}};
            for (const auto &mark : marks) {
                painted.seen = {};
                curve->installEventFilter(&painted);
                curve->setLivePoints(mark);
                settle(30);
                curve->removeEventFilter(&painted);
                const QImage now = picture();
                for (int y = 0; y < now.height(); ++y) for (int x = 0; x < now.width(); ++x) {
                    if (painted.seen.contains(QPoint(x, y))) screen.setPixel(x, y, now.pixel(x, y));
                    else CHECK(screen.pixel(x, y) == now.pixel(x, y));
                }
            }
            return EXIT_SUCCESS;
        }},
        {"several selected points show the first one", [&] {
            fresh();
            for (int i = 40; i <= 45; ++i) hand.click(w.pixel(i), Qt::ControlModifier);
            hand.click(w.pixel(45), Qt::ControlModifier);
            CHECK(curve->selection().size() == 5 && a.facts()[1]->text() == QStringLiteral("Voltage: 650 mV"));
            return EXIT_SUCCESS;
        }},
        {"the first arrow takes the marked point", [&] {
            fresh();
            typeKey(curve, Qt::Key_Right);
            CHECK(curve->selection() == QSet<int>{0});
            typeKey(curve, Qt::Key_Right);
            CHECK(curve->selection() == QSet<int>({0, 1}));
            return EXIT_SUCCESS;
        }},
        {"another point of the selection shows its own values", [&] {
            fresh();
            a.setOffset(61, -40);
            w.select(60, 62);
            hand.click(w.pixel(61));
            CHECK(curve->selection().size() == 3 && a.facts()[1]->text() == QStringLiteral("Voltage: 755 mV") && a.point()->value() == -40);
            return EXIT_SUCCESS;
        }},
        {"the cap of a flatten goes with it, a cap set by hand stays", [&] {
            const auto flatten = [&] {
                a.flat()->setValue(60);
                typeKey(a.flat()->findChild<QLineEdit *>(), Qt::Key_Return);
                CHECK(a.flatFrom() == 60 && a.cap()->value() == 1815);
                return EXIT_SUCCESS;
            };
            const auto edit = [&] { hand.click(w.pixel(70)); a.point()->setValue(-10); };
            fresh();
            CHECK(flatten() == EXIT_SUCCESS);
            edit();
            CHECK(a.flatFrom() < 0 && a.cap()->value() < 210);
            a.undo();
            CHECK(a.flatFrom() == 60 && a.cap()->value() == 1815);
            // A drag that comes back to where it began keeps both.
            curve->selectAll();
            hand.press(empty);
            hand.move(0, 40);
            CHECK(a.flatFrom() < 0 && a.cap()->value() < 210);
            hand.move(0, -40);
            hand.release();
            CHECK(a.flatFrom() == 60 && a.cap()->value() == 1815);
            // Before the flatten: a cap of one's own comes back. After it: it stays.
            fresh();
            a.cap()->setValue(2400);
            CHECK(flatten() == EXIT_SUCCESS);
            edit();
            CHECK(a.flatFrom() < 0 && a.cap()->value() == 2400);
            fresh();
            CHECK(flatten() == EXIT_SUCCESS);
            a.cap()->setValue(1700);
            edit();
            CHECK(a.flatFrom() < 0 && a.cap()->value() == 1700);
            return EXIT_SUCCESS;
        }},
        {"Undo and Redo bring the compensation back", [&] {
            fresh();
            a.comp()->setValue(90);
            a.cap()->setValue(2400);
            a.comp()->setValue(100);
            a.undo();
            CHECK(a.cap()->value() == 2400 && a.comp()->value() == 90);
            a.redo();
            CHECK(a.cap()->value() == 2400 && a.comp()->value() == 100);
            return EXIT_SUCCESS;
        }},
        {"a scene during a validation makes its result void", [&] {
            fresh();
            const auto before = a.log().count("Validation discarded");
            const auto readsBefore = reads();
            a.validate();
            CHECK(a.busy());
            tab.curveWrittenByScene();
            CHECK(waitFor([&] { return a.log().count("Validation discarded") > before; }, 5000));
            CHECK(reads() == readsBefore + 1);
            return EXIT_SUCCESS;
        }},
        {"Read Curve shows the VRAM lock in effect and keeps unsaved edits aside", [&] {
            fresh();
            a.results(dir);
            const QJsonObject device{{"schema", 1}, {"mapping", "single_visible_physical_gpu"}, {"uuid", UUID},
                                     {"pci", "00000000:01:00.0"}, {"driver", "610.1"}, {"vbios", "1.2"}};
            const auto readCurve = [&](const QJsonValue &lock, const QJsonArray &points = readback()) {
                a.readCurve();
                write("nvcurve_read.json", QJsonDocument(QJsonObject{{"request_id", helperCalls.last().value("request_id")}, {"gpu", "RTX"},
                    {"device_identity", device}, {"vf_curve", points}, {"mem_offset_mhz", 0}, {"mem_lock_record", lock}}).toJson());
                reply({{"ok", true}});
            };
            const QJsonObject unlocked{{"range", QJsonValue()}};
            readCurve(QJsonObject{{"range", QJsonArray{5000, 14001}}});
            CHECK(a.lockMin()->value() == 5000 && a.lockMax()->value() == 14001 && !a.unsaved());
            // An older draft's lock does not outlive the read.
            a.lockMax()->setValue(9000);
            readCurve(unlocked);
            CHECK(a.lockMin()->value() == 0 && a.lockMax()->value() == 0 && a.lockMax()->text() == QStringLiteral("–"));
            a.lockMax()->setValue(9000);
            readCurve(QJsonValue());
            CHECK(a.lockMax()->value() == 0 && a.lockMax()->text() == QStringLiteral("?") && a.log().contains("VRAM lock in effect is unknown"));
            readCurve(unlocked);
            CHECK(a.lockMax()->text() == QStringLiteral("–"));
            // A failed Apply asks for a read; the draft can be put back on the same curve.
            a.setOffset(60, -40);
            a.mem()->setValue(500);
            a.lockMax()->setValue(9000);
            const auto draft = a.draft();
            a.apply();
            CHECK(pendingOp == QStringLiteral("apply_gpu_offsets"));
            reply({{"ok", false}});
            readCurve(unlocked);
            CHECK(offsets() == none && !a.unsaved() && !a.restoreEdits()->isHidden() && a.restoreEdits()->isEnabled());
            readCurve(unlocked);  // nothing to lose this time: the edits are still there
            a.restoreEdits()->click();
            CHECK(a.draft() == draft && a.restoreEdits()->isHidden());
            // Not on a curve with other points.
            auto other = readback();
            other.removeLast();
            readCurve(unlocked, other);
            CHECK(a.restoreEdits()->isHidden() && a.log().contains("do not fit any more"));
            return EXIT_SUCCESS;
        }},
        {"a point above 127 can be flattened", [&] {
            fresh();
            auto points = readback();
            for (int i = 127; i < 140; ++i)
                points.append(QJsonObject{{"domain", "gpu"}, {"index", i}, {"volt_uV", 450000 + 5000 * i}, {"freq_kHz", 2790000},
                                          {"freq_offset_kHz", 0}, {"base_kHz", 2790000}});
            a.load(points, QString::fromLatin1(UUID));
            w.select(135, 135);
            CHECK(a.flat()->value() == 135);
            typeKey(a.flat()->findChild<QLineEdit *>(), Qt::Key_Return);
            CHECK(a.flatFrom() == 135);
            a.undo();
            return EXIT_SUCCESS;
        }},
        {"a flatten beyond the curve says so", [&] {
            fresh();
            const auto before = a.log();
            a.flat()->setValue(127);
            typeKey(a.flat()->findChild<QLineEdit *>(), Qt::Key_Return);
            CHECK(a.flatFrom() < 0 && a.log() != before);
            return EXIT_SUCCESS;
        }},
        {"a driver that hangs leaves no old load on the page", [&] {
            CHECK(a.poll() && a.usage() != QStringLiteral("GPU — · MEM —"));
            a.driverHangs();
            settle(8050);
            a.kick();
            CHECK(a.usage() == QStringLiteral("GPU — · MEM —"));
            return EXIT_SUCCESS;
        }},
    };
    int failed = 0;
    for (const auto &[name, test] : cases) {
        const bool passed = test() == EXIT_SUCCESS;
        if (!passed) { std::fprintf(stderr, "  in: %s\n", name); ++failed; }
        if (pendingReply) reply({{"ok", false}});
        a.readAgain();
        curve->setLivePoints({});
    }
    CHECK(failed == 0);
    return EXIT_SUCCESS;
}

/// Counts how deep resize events nest in each other: a layout that answers its own resize runs out of stack.
struct DepthApplication : QApplication {
    using QApplication::QApplication;
    int depth = 0, deepest = 0;
    bool notify(QObject *o, QEvent *e) override {
        if (e->type() != QEvent::Resize) return QApplication::notify(o, e);
        deepest = std::max(deepest, ++depth);
        CHECK(depth < 200);
        const bool done = QApplication::notify(o, e);
        --depth;
        return done;
    }
};

/// The page made as small as it goes and back, in steps and jumps, while the live values come in.
static int shrink(DepthApplication &app, QWidget &window, NvidiaTab &tab, NvidiaTabTestAccess &a) {
    a.load(readback(), QString::fromLatin1(UUID));
    a.tools({});
    a.live()->setChecked(true);
    window.setMinimumSize(620, 420);
    // Compact rows, a small font and a selected curve, pixel by pixel: with these the three cards under the graph once turned
    // without end at the width where they just fit beside each other.
    CHECK(theme::saveCompactDensity(true));
    QFont small = app.font();
    small.setPointSize(9);
    app.setFont(small);
    theme::load();
    theme::apply(app);
    a.curve()->selectAll();
    app.deepest = 0;
    for (int step = 0; step <= 600; ++step) {
        window.resize(step <= 300 ? 1200 - step : 600 + step, 560);
        tab.resize(window.size());
        for (int i = 0; i < 3; ++i) QCoreApplication::processEvents();
    }
    CHECK(app.deepest <= 40);
    QList<QSize> sizes;
    for (int i = 0; i <= 60; ++i) sizes << QSize(1100 - 8 * i, 900 - 8 * i);
    for (int i = 60; i >= 0; i -= 2) sizes << QSize(1100 - 8 * i, 900 - 8 * i);
    QRandomGenerator random(20261227);
    for (int i = 0; i < 250; ++i) sizes << QSize(random.bounded(620, 1101), random.bounded(420, 901));
    app.deepest = 0;
    int n = 0;
    for (const QSize &size : std::as_const(sizes)) {
        window.resize(size);
        tab.resize(window.size());
        a.showClock(++n % 3 ? 180u : 1500u);
        a.showProbe(n % 2 ? QStringLiteral("Possible stretching · gap 12.5%") : QString());
        if (n % 4 == 0) (void)tab.grab();
        for (int i = 0; i < 4; ++i) QCoreApplication::processEvents();
        CHECK(app.depth == 0 && tab.size() == window.size());
    }
    std::fprintf(stderr, "%d sizes, resize events nested %d deep\n", n, app.deepest);
    CHECK(app.deepest <= 40);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv) {
    if (argc == 3 && QByteArray(argv[1]) == "--vf-clock-probe") {
        const QByteArray mode = qgetenv("CENTURION_TEST_PROBE");
        if (mode == "real") return vfprobe::run(argv[2]);
        if (QFile log(qEnvironmentVariable("CENTURION_TEST_DIR") + "/probe-calls"); log.open(QIODevice::Append))
            log.write(QByteArray::number(QCoreApplication::applicationPid()) + " --vf-clock-probe " + argv[2] + '\n');
        if (mode == "hang") QThread::sleep(30);
        std::fputs(qgetenv("CENTURION_TEST_PROBE_OUT").constData(), stdout);
        return qgetenv("CENTURION_TEST_PROBE_EXIT").toInt();
    }
    const bool minimal = argc == 2 && QByteArray(argv[1]) == "--minimal";
    const bool widgetOnly = argc == 2 && QByteArray(argv[1]) == "--widget";
    QTemporaryDir home;
    if (!home.isValid()) return 90;
    dir = home.path();
    qputenv("CENTURION_TEST_DIR", dir.toUtf8());
    for (const char *name : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"})
        qputenv(name, dir.toUtf8());
    qunsetenv("CENTURION_NVCURVE_FAKE");
    QFile smi(dir + QStringLiteral("/nvidia-smi"));
    if (!smi.open(QIODevice::WriteOnly)) return 91;
    smi.write(QStringLiteral(
        "#!/bin/sh\n"
        "echo \"$$ $*\" >> '%1/smi-calls'\n"
        "case \"$(cat '%1/smi-mode')\" in\n"
        "  slow) exec sleep 30 ;;\n"
        "  late) sleep 0.3; printf '        Graphics : 875.000 mV\\n' ;;\n"
        "  na) printf '    Voltage\\n        Graphics                          : N/A\\n' ;;\n"
        "  zero) printf '        Graphics : 0.000 mV\\n' ;;\n"
        "  garbage) printf 'garbage\\n' ;;\n"
        "  *) printf '    Voltage\\n        Graphics                          : 875.000 mV\\n' ;;\n"
        "esac\n").arg(dir).toUtf8());
    smi.close();
    smi.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    write("smi-mode", "875");

    DepthApplication app(argc, argv);
    if (widgetOnly) return widget();
    const bool steadyOnly = argc == 2 && QByteArray(argv[1]) == "--steady";
    const bool shrinkOnly = argc == 2 && QByteArray(argv[1]) == "--shrink";
    const bool editOnly = argc == 2 && QByteArray(argv[1]) == "--edit";
    QTranslator translation;
    if (steadyOnly || shrinkOnly || editOnly) {
        theme::apply(app);
        CHECK(theme::experimentalEnabled());
        if (const QString qm = qEnvironmentVariable("CENTURION_TEST_QM"); !qm.isEmpty()) {
            CHECK(translation.load(qm));
            app.installTranslator(&translation);
        }
    }
    QWidget window;
    window.resize(1844, 852);
    auto *tab = new NvidiaTab(&window);
    NvidiaTabTestAccess a{*tab};
    a.skipFirstRead();
    // Reopening the tab must never depend on the host's GPU or runtime power state.
    a.pciDevices(dir + "/pci");
    CHECK(QDir(dir).mkpath("pci/card0/power"));
    write("pci/card0/vendor", "0x10de\n");
    write("pci/card0/class", "0x030000\n");
    write("pci/card0/power/runtime_status", "suspended\n");
    // Fixed system locations only; Gentoo's nvidia-drivers installs nvidia-smi in /opt/bin.
    if (!a.tools().contains(QStringLiteral("/usr/bin/nvidia-smi")) || !a.tools().contains(QStringLiteral("/opt/bin/nvidia-smi"))) return 93;
    for (const auto &path : a.tools()) if (!path.startsWith('/')) return 94;
    a.tools({dir + QStringLiteral("/nvidia-smi")});
    // Slow warm-device initialization must not block the show event or GUI event loop.
    qputenv("CENTURION_FAKE_NVML_INIT_DELAY_MS", "650");
    window.show();
    tab->resize(window.size());
    if (!waitFor([&] { return tab->isVisible(); }, 2000)) return 92;
    a.stopTimer();
    // A suspended card is not asked anything: its driver session would wake it.
    CHECK(!a.pendingStats());
    bool eventDelivered = false;
    QTimer::singleShot(0, &window, [&] { eventDelivered = true; });
    CHECK(waitFor([&] { return eventDelivered; }, 300));
    write("pci/card0/power/runtime_status", "active\n");
    a.kick();
    CHECK(a.pendingStats());
    eventDelivered = false;
    QTimer::singleShot(0, &window, [&] { eventDelivered = true; });
    CHECK(waitFor([&] { return eventDelivered; }, 300));
    CHECK(a.pendingStats());
    CHECK(a.poll());
    qunsetenv("CENTURION_FAKE_NVML_INIT_DELAY_MS");
    CHECK(a.metricCaptions().size() == 8);
    if (steadyOnly) return steady(window, *tab, a);
    if (editOnly) return editing(window, *tab, a);
    if (shrinkOnly) return shrink(app, window, *tab, a);
    if (int rc = status(a, minimal)) return rc;
    if (minimal) return EXIT_SUCCESS;
    a.load(readback(), QString::fromLatin1(UUID));
    if (int rc = voltage(*tab, a)) return rc;
    if (int rc = probe(*tab, a)) return rc;
    const auto reads = [] {
        return std::count_if(helperCalls.cbegin(), helperCalls.cend(), [](const QJsonObject &call) {
            return call.value("op") == QStringLiteral("read_gpu_curve");
        });
    };
    CHECK(reads() == 0);  // both reopens above had a suspended card
    if (int rc = planning(window, a)) return rc;
    if (int rc = planningWithTests(a)) return rc;
    if (int rc = applying(a)) return rc;
    if (int rc = idleCard(a)) return rc;
    helperCalls.clear();  // only the reads the page asks for itself are counted below
    a.load(readback(), QString::fromLatin1(UUID));
    write("pci/card0/power/runtime_status", "active\n");
    tab->hide();
    tab->show();
    a.stopTimer();
    CHECK(waitFor([&] { return reads() == 1; }, 2000));
    CHECK(pendingOp == QStringLiteral("read_gpu_curve"));
    reply({{"ok", false}});  // no real helper output file in this fixture
    // A scene wrote the curve while the page is open: it is read again, but unsaved edits are never replaced.
    a.load(readback(), QString::fromLatin1(UUID));
    tab->curveWrittenByScene();
    CHECK(reads() == 2);
    reply({{"ok", false}});
    const int cap = a.cap()->value();
    a.cap()->setValue(cap == 2400 ? 2500 : 2400);
    tab->curveWrittenByScene();
    CHECK(reads() == 2 && a.log().contains("Your unsaved edits are kept"));
    a.cap()->setValue(cap);
    if (int rc = widget()) return rc;
    // The tab goes while nvidia-smi still runs: the process is a child that ends after ~NvidiaTab, and must not call back into it.
    CHECK(waitFor([&] { return !a.voltageJob(); }, 3000));
    a.load(readback(), QString::fromLatin1(UUID));
    write("smi-mode", "slow");
    a.live()->setChecked(false);
    a.live()->setChecked(true);
    CHECK(waitFor([&] { return a.voltageJob() && a.voltageJob()->state() == QProcess::Running; }, 2000));
    delete tab;
    return EXIT_SUCCESS;
}
