#include "batterypage.h"
#include "batteryadvice.h"
#include "diagsources.h"
#include "charts.h"
#include "dgpupage.h"
#include "dgpuusage.h"
#include "privileged.h"
#include "scenes.h"
#include "sysinfo.h"
#include "telemetryservice.h"
#include <QCoreApplication>
#include <QThreadPool>
#include <QPointer>
#include "theme.h"
#include "userhelper.h"
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <cerrno>
#include <sys/stat.h>

#ifdef CENTURION_HOME_TEST
namespace sysinfo { extern QString testPower; }
#endif

static constexpr int TICK_MS = 60000, NOW_MS = 5000;
static constexpr qint64 MAX_GAP_MS = 10 * 60 * 1000;  // a longer gap between samples is not counted
static constexpr qint64 SUSPEND_SLACK_MS = 5000;      // wall clock ahead of the monotonic one = the machine slept
static constexpr int MAX_DAYS = 730;
static constexpr int SAVE_EVERY = 10;                 // ticks
static constexpr int FULL_PERCENT = 98;               // "at full charge" for the charger history
static constexpr int MAX_DRAINS = 100;

QString BatteryPage::file() {
    QString dir = qEnvironmentVariable("XDG_STATE_HOME");
    if (dir.isEmpty()) dir = QDir::homePath() + QStringLiteral("/.local/state");
    return dir + QStringLiteral("/centurion/battery.json");
}

bool BatteryPage::present() { return sysinfo::batteryPresent(); }

static QLabel *muted(const QString &t) {
    auto *l = new QLabel(t);
    l->setWordWrap(true);
    l->setProperty("tone", "muted");
    return l;
}

static QTreeWidget *table(const QStringList &head) {
    auto *t = new QTreeWidget;
    t->setColumnCount(head.size());
    t->setHeaderLabels(head);
    t->setRootIsDecorated(false);
    t->setAlternatingRowColors(true);
    for (int i = 0; i < head.size() - 1; ++i) t->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    t->header()->setStretchLastSection(true);
    return t;
}

// Only an absent file means a new history. Preserve unrecognized fields,
// but reject containers that toArray()/toObject() would silently discard.
static std::optional<QJsonObject> readHistory(const QString &path) {
    struct stat st{};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) {
        if (errno == ENOENT) return QJsonObject{};
        return std::nullopt;
    }
    if (!QFileInfo(path).isFile()) return std::nullopt;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() >= HistoryWriter::limit) return std::nullopt;
    const auto bytes = f.read(HistoryWriter::limit);
    if (f.error() != QFile::NoError || bytes.size() >= HistoryWriter::limit || !f.atEnd()) return std::nullopt;
    const auto doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject()) return std::nullopt;
    const auto data = doc.object();
    for (const auto &key : {"capacity", "usb_power_events", "ac_drain"})
        if (data.contains(key) && !data.value(key).isArray()) return std::nullopt;
    for (const auto &key : {"scenes", "ac_days"})
        if (data.contains(key) && !data.value(key).isObject()) return std::nullopt;
    return data;
}

BatteryPage::BatteryPage(QWidget *parent) : QWidget(parent) {
    mono_.start();
    if (const auto history = readHistory(file())) {
        data_ = *history;
        historyLoaded_ = true;
    }
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(theme::spacing().pageMargins());
    root->setSpacing(theme::spacing().row);
    historyWarning_ = muted(tr("Could not load battery.json. The original file is preserved. History changes will not be saved this session."));
    historyWarning_->setVisible(!historyLoaded_);
    root->addWidget(historyWarning_);
    now_ = new QLabel;
    now_->setTextFormat(Qt::RichText);
    root->addWidget(now_);

    root->addWidget(new QLabel(tr("<b>On Battery, per Scene</b>")));
    scenes_ = table({tr("Scene"), tr("Time on battery"), tr("Average draw"), tr("Full charge lasts ~")});
    root->addWidget(scenes_, 1);
    scenesChart_ = new BarChart;
    root->addWidget(scenesChart_);
    root->addWidget(muted(tr("Energy actually taken from the battery while each scene was active (energy counter differences, "
                                         "sleep excluded). \"Full charge lasts\" = today's full capacity ÷ the average draw.")));

    root->addWidget(new QLabel(tr("<b>Capacity History</b>")));
    root->addWidget(muted(tr("Historical capacity readings do not identify battery replacement. Interpret wear trends only for the same battery.")));
    batInfo_ = new QLabel;
    batInfo_->setTextFormat(Qt::RichText);
    batInfo_->setVisible(false);
    root->addWidget(batInfo_);
    wear_ = new QLabel;
    wear_->setTextFormat(Qt::RichText);
    root->addWidget(wear_);
    forecast_ = new QLabel;
    forecast_->setWordWrap(true);
    root->addWidget(forecast_);
    healthChart_ = new LineChart;
    root->addWidget(healthChart_);
    capacity_ = table({tr("Date"), tr("Full charge"), tr("Health"), tr("Cycles")});
    root->addWidget(capacity_, 1);

    root->addWidget(new QLabel(tr("<b>Charger Use</b>")));
    advice_ = new QLabel;
    advice_->setWordWrap(true);
    root->addWidget(advice_);
    longLife_ = new QPushButton(tr("Set charge mode to Long_Life…"));
    longLife_->setVisible(false);
    connect(longLife_, &QPushButton::clicked, this, &BatteryPage::setLongLife);
    root->addWidget(longLife_, 0, Qt::AlignLeft);
    drains_ = table({tr("Started"), tr("Length"), tr("Battery lost"), tr("Scene")});
    root->addWidget(drains_, 1);
    root->addWidget(muted(tr("Battery decreases between samples with the adapter online. Duration covers the sampling interval. "
                             "The advice uses the last %1 days.").arg(batteryadvice::WINDOW_DAYS)));

    usbEvents_ = table({tr("Observed"), tr("USB-C power"), tr("Battery")});
    usbEvents_->setMaximumHeight(145);
    for (const auto &event : data_.value("usb_power_events").toArray()) {
        const auto o = event.toObject();
        new QTreeWidgetItem(usbEvents_, {o["time"].toString(), o["ports"].toString(), o["battery"].toString()});
    }
    usbEvents_->setVisible(usbEvents_->topLevelItemCount() > 0);
    root->addWidget(usbEvents_);
#ifndef CENTURION_HOME_TEST
    auto *usbTimer = new QTimer(this);
    connect(usbTimer, &QTimer::timeout, this, &BatteryPage::sampleUsbPower);
    usbTimer->start(5000);
    sampleUsbPower();
#endif

    auto *row = new QHBoxLayout;
    row->addStretch(1);
    auto *reset = new QPushButton(tr("Reset scene statistics"));
    connect(reset, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Battery"), tr("Forget the per-scene battery statistics? The capacity history is kept.")) != QMessageBox::Yes) return;
        resetScenes();
    });
    row->addWidget(reset);
    root->addLayout(row);

    timer_ = new QTimer(this);
    timer_->setTimerType(Qt::VeryCoarseTimer);
    connect(timer_, &QTimer::timeout, this, [this] { tick(); });
    nowTimer_ = new QTimer(this);
    nowTimer_->setInterval(NOW_MS);
    connect(nowTimer_, &QTimer::timeout, this, &BatteryPage::requestDisplay);
    if (!qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")) {
        timer_->start(TICK_MS);
        QTimer::singleShot(20000, this, [this] { tick(true); });
    }
}

struct UsbPowerEvent {
    QString signature, summary, stamp, detail;
};

static std::optional<UsbPowerEvent> readUsbEvent(const QString &previous) {
    auto read = [](const QString &path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readLine()).trimmed() : QString{};
    };
#ifdef CENTURION_HOME_TEST
    const QDir supplies(sysinfo::testPower);
#else
    const QDir supplies("/sys/class/power_supply");
#endif
    QStringList ports;
    bool online = false;
    for (const auto &name : supplies.entryList({"ucsi-source-psy*"}, QDir::Dirs)) {
        const QDir port(supplies.filePath(name));
        const QString state = read(port.filePath("online"));
        QString description = name.section(':', -1) + " ";
        if (state == "1") {
            online = true;
            description += BatteryPage::tr("online") + " " + read(port.filePath("usb_type")).section('[', -1).section(']', 0, 0);
            for (const auto &key : {QStringLiteral("voltage_max"), QStringLiteral("current_max")}) {
                bool ok = false;
                double value = read(port.filePath(key)).toDouble(&ok);
                if (ok && value > 0) description += BatteryPage::tr(" · max %1 %2").arg(value / 1e6).arg(key == "voltage_max" ? "V" : "A");
            }
        } else description += state == "0" ? BatteryPage::tr("offline") : BatteryPage::tr("unknown");
        ports << description;
    }
    if (ports.isEmpty() && previous.isEmpty()) return {};
    const QString summary = ports.isEmpty() ? BatteryPage::tr("No UCSI supplies") : ports.join(" / ");
    // Only online ports include battery status in the change signature.
    if (!online && summary == previous) return {};
    const auto battery = sysinfo::batteryState();
    const QString signature = summary + (online ? battery.status : QString{});
    if (signature == previous) return {};
    const QString stamp = QDateTime::currentDateTime().toString(Qt::ISODate);
    QString detail = battery.status;
    if (battery.capacity >= 0) detail += BatteryPage::tr(" (%1%)").arg(battery.capacity);
    return UsbPowerEvent{signature, summary, stamp, detail};
}

void BatteryPage::sampleUsbPower() {
    // History runs independently of the visible page. Do not stack polls
    // when a firmware read takes longer than the five-second interval.
    if (usbPending_) return;
    usbPending_ = true;
    QPointer<BatteryPage> self(this);
    QThreadPool::globalInstance()->start([self, previous = lastUsbState_] {
        const auto event = readUsbEvent(previous);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, event] {
            if (!self) return;
            self->usbPending_ = false;
            if (!event) return;
            self->lastUsbState_ = event->signature;
            self->recordUsbEvent(event->summary, event->stamp, event->detail);
        }, Qt::QueuedConnection);
    });
}

void BatteryPage::recordUsbEvent(const QString &summary, const QString &stamp, const QString &detail) {
    auto events = data_.value("usb_power_events").toArray();
    events.prepend(QJsonObject{{"time", stamp}, {"ports", summary}, {"battery", detail}});
    while (events.size() > 100) events.removeLast();
    data_["usb_power_events"] = events;
    save();
    usbEvents_->insertTopLevelItem(0, new QTreeWidgetItem({stamp, summary, detail}));
    while (usbEvents_->topLevelItemCount() > 100) delete usbEvents_->takeTopLevelItem(100);
    usbEvents_->show();
}

BatteryPage::~BatteryPage() {
    if (!historyLoaded_) return;
    writer_.close(file(), data_, dirty_ != 0);
}

void BatteryPage::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    if (!session_) session_ = std::make_shared<QObject>();
    now_->setText(tr("Reading battery…"));
    refreshTables();
    requestDisplay();
    refreshAdvice();
#ifndef CENTURION_HOME_TEST
    refreshForecast();
    if (!infoAsked_) refreshInfo();
#endif
    nowTimer_->start();
}

void BatteryPage::requestDisplay() {
    if (!session_ || displayPending_ || !isVisible()) return;
    displayPending_ = true;
    using M = sysinfo::PresentationMetric;
    TelemetryService::instance().request({M::Battery}, session_.get(), [this](TelemetryService::Results results) {
        displayPending_ = false;
        if (!isVisible()) return;
        const auto reading = results.value(int(M::Battery));
        const auto previousFull = display_ ? display_->fullWh : -1;
        display_ = reading.fresh() ? reading.batteryDetails : nullptr;
        if (display_) refreshNow(*display_);
        else now_->setText(tr("Battery reading unavailable."));
        if (previousFull != (display_ ? display_->fullWh : -1)) refreshTables();
        renderInfo();
    });
}

// Maker and manufacture date from the firmware (health-reader "battery_info"); static, asked once.
// With the date: the battery's age and the capacity lost per year so far (today's full vs design).
void BatteryPage::refreshInfo() {
    infoAsked_ = true;
    const QString helper = privileged::helperPath(QStringLiteral("health-reader"));
    if (!QFileInfo(helper).isExecutable()) return;
    privileged::run(helper, QJsonObject{{QStringLiteral("op"), QStringLiteral("battery_info")}}, this, [this](const privileged::Result &r) {
        if (!r.reached || !r.json.value(QStringLiteral("ok")).toBool()) return;  // unsupported or too old a helper: no line
        batteryInfo_ = r.json;
        renderInfo();
    });
}

void BatteryPage::renderInfo() {
    if (!isVisible() || batteryInfo_.isEmpty()) return;
    QStringList p;
    if (const QString maker = batteryInfo_.value(QStringLiteral("maker")).toString(); !maker.isEmpty())
        p << tr("Battery by <b>%1</b>").arg(maker.toHtmlEscaped());
    const QDate made = QDate::fromString(batteryInfo_.value(QStringLiteral("mfg_date")).toString(), Qt::ISODate);
    const QDate today = QDate::currentDate();
    if (made.isValid() && made <= today) {
        const qint64 days = made.daysTo(today);
        p << tr("made %1 (%2 months ago)").arg(made.toString(Qt::ISODate)).arg(days / 30);
        // Under three months the yearly figure is mostly the counter's noise.
        if (days >= 90 && display_ && display_->fullWh > 0 && display_->designWh > 0) {
            const double lost = std::max(0.0, 100.0 - display_->fullWh / display_->designWh * 100.0);
            p << tr("~%1 % of design capacity lost per year").arg(lost / (days / 365.25), 0, 'f', 1);
        }
    }
    if (p.isEmpty()) return;
    batInfo_->setText(p.join(QStringLiteral(" &nbsp;·&nbsp; ")));
    batInfo_->setVisible(true);
}

void BatteryPage::hideEvent(QHideEvent *e) {
    QWidget::hideEvent(e);
    nowTimer_->stop();
    session_.reset();
    displayPending_ = false;
    display_.reset();
    batInfo_->hide();
    longLife_->hide();
    advice_->clear();
    forecast_->clear();
    chargeFile_.clear();
}

struct BatteryPage::HistorySample {
    sysinfo::BatteryState battery;
    std::optional<bool> ac;
    bool confirmedOnline;
    QString scene;
    DgpuUsage::Counters gpu;
    qint64 wall, mono, suspend;
};

void BatteryPage::tick(bool startup) {
    // Independent of visibility. Drop overlapping ticks, including while
    // waiting for a pool thread or for the GUI to consume the last result.
    if (historyPending_) return;
    historyPending_ = true;
    const auto offset = sysinfo::suspendOffsetNs();
    const auto dev = usage_ ? usage_->device() : DgpuUsage::Device{};
    QPointer<BatteryPage> self(this);
    QThreadPool::globalInstance()->start([self, startup, offset, dev, clock = mono_] {
        if (!self) return;
        std::optional<HistorySample> result;
        if (sysinfo::sameAwakePeriod(offset, sysinfo::suspendOffsetNs())) {
            // Read the scene at acquisition, not when the job was queued.
            auto b = sysinfo::batteryState();
            bool confirmedOnline = false;
            const auto ac = scenes::onAc(true, &confirmedOnline);
            QString scene;
            if (b.present && (confirmedOnline || b.status == QLatin1String("Discharging"))) {
                scene = scenes::activeScene();
                if (scene.isEmpty()) scene = QStringLiteral("(no scene)");
            }
            QString path = dev.path;
            // Reuse the PCI path only while it still refers to the same device.
            if (!sensorincarnation::same(QFile::encodeName(path).constData(), dev.identity))
                path = DgpuPage::devicePath();
            result = HistorySample{b, ac, confirmedOnline, scene, DgpuUsage::readCounters(path),
                                   QDateTime::currentMSecsSinceEpoch(), clock.elapsed(), offset};
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, startup, result] {
            if (!self) return;
            self->historyPending_ = false;
            if (!result || !sysinfo::sameAwakePeriod(result->suspend, sysinfo::suspendOffsetNs())) {
                self->breakInterval();
                return;
            }
            self->applyHistory(*result, startup);
        }, Qt::QueuedConnection);
    });
}

void BatteryPage::breakInterval() {
    prevValid_ = acValid_ = false;
    drain_ = {};
    if (usage_) usage_->breakInterval();
}

void BatteryPage::applyHistory(const HistorySample &sample, bool startup) {
    const auto &[b, ac, confirmedOnline, scene, gpu, wall, mono, suspend] = sample;
    if (batterySource_ != b.source || !sysinfo::sameAwakePeriod(lastSuspend_, suspend))
        breakInterval();
    batterySource_ = b.source;
    lastSuspend_ = suspend;
    if (!usage_ && gpu.source.identity) {
        usage_ = new DgpuUsage(gpu.source.path, &DgpuPage::holdersAt, this);
        connect(usage_, &DgpuUsage::longAwake, this, &BatteryPage::dgpuAwake);
    }
    if (usage_) usage_->account(gpu, b.present && b.status == QLatin1String("Discharging"),
                                b.energyWh, wall, mono);
    // Once a day: capacity sample (also catches a GUI that runs for weeks).
    const QJsonArray cap = data_.value(QStringLiteral("capacity")).toArray();
    if (startup || cap.isEmpty() || cap.last().toObject().value(QStringLiteral("d")).toString() != QDate::currentDate().toString(Qt::ISODate)) sampleCapacity(b);

    // Charger history: time on the charger and at full charge, and the stretches where the charger was plugged in
    // but the battery still drained. Same gap rule as the scene statistics: a suspend or a long pause ends a stretch.
    // Keep the existing AC-time estimate. Drain requires explicit online
    // readings at both ends, even if the time estimate used a fallback.
    const bool onAc = ac == true;
    const qint64 acDMono = mono - acMono_, acDWall = wall - acWall_;
    const bool steady = acValid_ && acDMono > 0 && acDMono <= MAX_GAP_MS && std::abs(acDWall - acDMono) < SUSPEND_SLACK_MS;
    if (onAc && steady) accountCharger(acDMono / 1000.0, b.capacity >= FULL_PERCENT);
    if (confirmedOnline && b.present) trackDrain(sample, steady, acDMono);
    else drain_ = {};
    acValid_ = onAc;
    acWall_ = wall;
    acMono_ = mono;

    const bool dis = b.present && b.status == QLatin1String("Discharging") && b.energyWh >= 0;
    if (!dis) {
        prevValid_ = false;
        if (dirty_ >= SAVE_EVERY) save();
        return;
    }
    if (prevValid_) {
        const qint64 dMono = mono - prevMono_, dWall = wall - prevWall_;
        const double dWh = prevWh_ - b.energyWh;
        if (dMono > 0 && dMono <= MAX_GAP_MS && std::abs(dWall - dMono) < SUSPEND_SLACK_MS && dWh >= 0 && dWh < 50) {
            // Charged to the scene that was active over the interval (the earlier one on a switch).
            QJsonObject sc = data_.value(QStringLiteral("scenes")).toObject();
            QJsonObject e = sc.value(prevScene_).toObject();
            e[QStringLiteral("sec")] = e.value(QStringLiteral("sec")).toDouble() + dMono / 1000.0;
            e[QStringLiteral("wh")] = e.value(QStringLiteral("wh")).toDouble() + dWh;
            sc[prevScene_] = e;
            data_[QStringLiteral("scenes")] = sc;
            ++dirty_;
        }
    }
    prevValid_ = true;
    prevWh_ = b.energyWh;
    prevWall_ = wall;
    prevMono_ = mono;
    prevScene_ = scene;
    if (dirty_ >= SAVE_EVERY) save();
}

void BatteryPage::sampleCapacity(const sysinfo::BatteryState &b) {
    if (!b.present || b.fullWh <= 0) return;
    QJsonArray cap = data_.value(QStringLiteral("capacity")).toArray();
    const QString today = QDate::currentDate().toString(Qt::ISODate);
    QJsonObject e{{"d", today}, {"full", std::round(b.fullWh * 100) / 100},
                  {"captured_utc",QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}, {"boot",diagsrc::bootId()}, {"status",b.status}};
    if(std::isfinite(b.energyWh) && b.energyWh>=0) e["energy_wh"]=b.energyWh;
    if(std::isfinite(b.powerW) && b.powerW>=0) e["power_w"]=b.powerW;
    if(b.capacity>=0 && b.capacity<=100) e["capacity_pct"]=b.capacity;
    if (b.designWh > 0) e["design"] = std::round(b.designWh * 100) / 100;
    if (b.cycles >= 0) e["cycles"] = b.cycles;
    if (!cap.isEmpty() && cap.last().toObject().value(QStringLiteral("d")).toString() == today) cap.removeLast();
    cap.append(e);
    while (cap.size() > MAX_DAYS) cap.removeFirst();
    data_[QStringLiteral("capacity")] = cap;
    save();
}

void BatteryPage::accountCharger(double sec, bool full) {
    const QDate today = QDate::currentDate();
    const QString key = today.toString(Qt::ISODate);
    QJsonObject days = data_.value(QStringLiteral("ac_days")).toObject();
    QJsonObject d = days.value(key).toObject();
    d[QStringLiteral("ac")] = d.value(QStringLiteral("ac")).toDouble() + sec;
    if (full) d[QStringLiteral("full")] = d.value(QStringLiteral("full")).toDouble() + sec;
    days[key] = d;
    data_[QStringLiteral("ac_days")] = batteryadvice::pruned(days, today, batteryadvice::KEEP_DAYS);
    ++dirty_;
}

void BatteryPage::trackDrain(const HistorySample &sample, bool steady, qint64 elapsedMs) {
    // At a charge limit the EC may say "Not charging" for the whole game.
    // Compare confirmed online readings, independent of the status text.
    const auto &b = sample.battery;
    const int pct = b.capacity >= 0 && b.capacity <= 100 ? b.capacity : -1;
    const double wh = !b.energyUsesLiveVoltage && std::isfinite(b.energyWh) ? b.energyWh : -1;
    constexpr double NOISE_WH = 0.01;
    // Each channel is compared with its own value at the start of the stretch. A channel that stops
    // reading drops out of the stretch (what it lost so far stays); the stretch ends when no channel
    // from its start is left, after a suspend or gap (steady) and on a recharge.
    const bool pctOk = pct >= 0 && drain_.basePct >= 0, whOk = wh >= 0 && drain_.baseWh >= 0;
    // A recharge ends the stretch: a rise since the previous reading (percent, or energy beyond noise),
    // or back above the start.
    const bool recharge = (pctOk && (pct > drain_.basePct || (drain_.prevPct >= 0 && pct > drain_.prevPct)))
        || (whOk && (wh > drain_.baseWh + NOISE_WH || (drain_.prevWh >= 0 && wh > drain_.prevWh + NOISE_WH)));
    const bool counts = drain_.open && steady && (pctOk || whOk) && !recharge;
    if (counts) {
        drain_.sec += elapsedMs / 1000.0;
        if (!pctOk) drain_.basePct = -1;
        if (!whOk) drain_.baseWh = -1;
        double netWh = whOk ? drain_.baseWh - wh : 0;
        // A small rise is noise: offset it against the start before anything is recorded.
        if (whOk && netWh < 0) { if (!drain_.recorded) drain_.baseWh = wh; netWh = 0; }
        // Percent and energy are judged separately. A percent drop that the energy counter contradicts
        // (no net energy loss) is only a suspect reading: it counts once the next reading still shows it.
        const bool energyAgrees = !whOk || netWh > 0;
        const int seen = energyAgrees || drain_.prevPct < 0 ? pct : std::max(pct, drain_.prevPct);
        const int netPct = pctOk ? std::max(0, drain_.basePct - seen) : 0;
        const bool whLoss = std::round(netWh * 1e6) >= NOISE_WH * 1e6;
        // Recorded (or updated) only when the loss of the stretch grows: one row per stretch.
        const bool grew = netPct > drain_.pct || (whLoss && std::round(netWh * 100) > std::round(drain_.wh * 100));
        if (grew && netPct < 50 && netWh < 50) {
            auto rows = data_.value("ac_drain").toArray();
            if (drain_.recorded && !rows.isEmpty()) rows.removeLast();
            drain_.wh = std::max(drain_.wh, whLoss ? netWh : 0.0);
            drain_.pct = std::max(drain_.pct, netPct);
            QJsonObject row{{"t", drain_.start}, {"sec", std::round(drain_.sec)}, {"scene", drain_.scene}};
            if (drain_.wh >= 0.005) row["wh"] = std::round(drain_.wh * 100) / 100;
            if (drain_.pct > 0) row["pct"] = drain_.pct;
            rows.append(row);
            while (rows.size() > MAX_DRAINS) rows.removeFirst();
            data_["ac_drain"] = rows;
            drain_.recorded = true;
            // HC18 reads the file even while the game is still running.
            save();
            if (isVisible()) refreshDrains();
        }
    }
    // The scene at the start owns the preceding stretch. Split at a scene or day change, and start over
    // after anything that interrupted it.
    if (!counts || drain_.scene != sample.scene ||
        QDateTime::fromMSecsSinceEpoch(drain_.start).date() != QDateTime::fromMSecsSinceEpoch(sample.wall).date()) {
        drain_ = {};
        drain_.open = wh >= 0 || pct >= 0;
        drain_.start = sample.wall;
        drain_.scene = sample.scene;
        drain_.baseWh = wh;
        drain_.basePct = pct;
    }
    drain_.prevWh = wh;
    drain_.prevPct = pct;
}

static batteryadvice::ChargeModes readChargeModes(const QString &file) {
    if (file.isEmpty()) return {};
    QFile f(file);
    return f.open(QIODevice::ReadOnly) ? batteryadvice::parseChargeTypes(QString::fromLatin1(f.readAll())) : batteryadvice::ChargeModes{};
}

QString BatteryPage::chargeFile() {
#ifdef CENTURION_HOME_TEST
    if (sysinfo::testPower.isEmpty()) return {};
    const QDir root(sysinfo::testPower);
#else
    const QDir root(QStringLiteral("/sys/class/power_supply"));
#endif
    for (const QString &name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString dir = root.filePath(name);
        QFile type(dir + QStringLiteral("/type"));
        if (!type.open(QIODevice::ReadOnly) || QString::fromLatin1(type.readAll()).trimmed() != QLatin1String("Battery")) continue;
        if (QFileInfo(dir + QStringLiteral("/charge_types")).isFile()) return dir + QStringLiteral("/charge_types");
    }
    return {};
}

void BatteryPage::setLongLife() {
    if (chargeFile_.isEmpty()) return;
    if (QMessageBox::question(this, tr("Charge Mode"),
                              tr("Set the battery charge mode to Long_Life? Charging then stops around 80 %. Asks for your password.")) != QMessageBox::Yes)
        return;
    privileged::run(privileged::helperPath(QStringLiteral("legion-profile-helper")),
                    QJsonObject{{"device", "charge_type"}, {"value", "Long_Life"}}, this, [this](const privileged::Result &r) {
                        if (!r.ok()) { advice_->setText(tr("Could not change the charge mode: %1").arg(r.message())); return; }
                        refreshAdvice();
                    });
}

void BatteryPage::resetScenes() {
    data_.remove(QStringLiteral("scenes"));
    prevValid_ = false;
    save();
    refreshTables();
}

void BatteryPage::save() {
    if (!historyLoaded_) return;
    // Count changes after submission. Completion must never clear them.
    dirty_ = 0;
    writer_.save(file(), data_, [this](bool ok, bool again) {
        if (again) return save();
        if (!ok) {
            dirty_ = SAVE_EVERY;
            historyWarning_->setText(tr("Battery history could not be saved. Changes are in memory and will be retried."));
        }
        historyWarning_->setVisible(!ok);
    });
}

void BatteryPage::refreshNow(const sysinfo::BatteryState &b) {
    if (!b.present) { now_->setText(tr("No battery reported.")); return; }
    QStringList p;
    if (b.capacity >= 0) p << QStringLiteral("<b>%1%</b>").arg(b.capacity);
    if (!b.status.isEmpty()) p << b.status;
    if (b.powerW >= 0.1 && (b.status == QLatin1String("Discharging") || b.status == QLatin1String("Charging")))
        p << QStringLiteral("%1 W").arg(b.powerW, 0, 'f', 1);
    if (const int m = b.minutesLeft(); m >= 0 && m < 48 * 60)
        p << (b.status == QLatin1String("Charging") ? QStringLiteral("full in ~<b>%1</b>") : QStringLiteral("~<b>%1</b> left at this draw")).arg(sysinfo::formatMinutes(m));
    if (b.energyWh >= 0 && b.fullWh > 0) p << QStringLiteral("%1 / %2 Wh").arg(b.energyWh, 0, 'f', 1).arg(b.fullWh, 0, 'f', 1);
    now_->setText(QStringLiteral("Now: ") + p.join(QStringLiteral(" &nbsp;·&nbsp; ")));
}

void BatteryPage::refreshForecast() {
    userhelper::run(QJsonObject{{QStringLiteral("op"), QStringLiteral("battery_trend")}}, session_.get(), [this](const QJsonObject &r) {
        const QString status = r.value(QStringLiteral("status")).toString();
        const double health = r.value(QStringLiteral("health")).toDouble(), months = r.value(QStringLiteral("months_to_80")).toDouble();
        if (!r.value(QStringLiteral("ok")).toBool()) forecast_->clear();
        else if (status == QLatin1String("insufficient")) forecast_->setText(tr("Wear forecast after 30 daily samples within 180 days (%1 so far).").arg(r.value(QStringLiteral("samples")).toInt()));
        else if (status == QLatin1String("no_decline")) forecast_->setText(tr("Wear forecast: health is not falling yet, so there is no trend to project."));
        else if (status == QLatin1String("at_or_below")) forecast_->setText(tr("Health is already at or below 80 % of design (now %1 %).").arg(health, 0, 'f', 1));
        else forecast_->setText(tr("Wear forecast: at this rate health reaches 80 % of design in about %1 months (now %2 %).").arg(months, 0, 'f', 0).arg(health, 0, 'f', 1));
    });
}

void BatteryPage::refreshTables() {
    const double fullWh = display_ ? display_->fullWh : -1;
    scenes_->clear();
    const QJsonObject sc = data_.value(QStringLiteral("scenes")).toObject();
    QStringList order = sc.keys();
    QVector<BarChart::Bar> bars;
    std::sort(order.begin(), order.end(), [&sc](const QString &a, const QString &b) {
        return sc.value(a).toObject().value(QStringLiteral("sec")).toDouble() > sc.value(b).toObject().value(QStringLiteral("sec")).toDouble();
    });
    for (const QString &name : order) {
        const QJsonObject o = sc.value(name).toObject();
        const double sec = o.value(QStringLiteral("sec")).toDouble(), wh = o.value(QStringLiteral("wh")).toDouble();
        if (sec < 60) continue;
        const double w = wh / (sec / 3600.0);
        const QString lasts = (w > 0.5 && fullWh > 0) ? sysinfo::formatMinutes(int(fullWh / w * 60)) : QStringLiteral("—");
        // Under ten minutes the energy counter's steps dominate: shown, but marked as rough.
        const QString avg = QStringLiteral("%1 W").arg(w, 0, 'f', 1) + (sec < 600 ? QStringLiteral("  (rough)") : QString());
        scenes_->addTopLevelItem(new QTreeWidgetItem({name, sysinfo::formatMinutes(int(sec / 60)), avg, lasts}));
        bars << BarChart::Bar{name, w, avg};
    }
    scenesChart_->setBars(bars);
    if (!scenes_->topLevelItemCount())
        scenes_->addTopLevelItem(new QTreeWidgetItem({tr("No time on battery recorded yet."), QString(), QString(), QString()}));

    capacity_->clear();
    const QJsonArray cap = data_.value(QStringLiteral("capacity")).toArray();
    for (int i = cap.size() - 1; i >= 0; --i) {
        const QJsonObject e = cap.at(i).toObject();
        const double full = e.value(QStringLiteral("full")).toDouble(), design = e.value(QStringLiteral("design")).toDouble();
        auto *item=new QTreeWidgetItem({e.value(QStringLiteral("d")).toString(), full>0?QStringLiteral("%1 Wh").arg(full, 0, 'f', 1):QStringLiteral("—"),
                                                        design > 0 && full>0 ? QStringLiteral("%1%").arg(100 * full / design, 0, 'f', 1) : QStringLiteral("—"),
                                                        e.value(QStringLiteral("cycles")).isDouble() ? QString::number(e.value(QStringLiteral("cycles")).toInt()) : QStringLiteral("—")});
        const auto metric=[&](const char *key,const QString &unit) {const auto v=e.value(QLatin1String(key));return v.isDouble()?QString::number(v.toDouble(),'f',2)+unit:QStringLiteral("—");};
        item->setToolTip(0,tr("Capture: %1\nBoot: %2\nBattery status: %3\nCharge: %4\nEnergy: %5\nPower: %6\nBattery replacement cannot be established from these records.").arg(e.value("captured_utc").toString(QStringLiteral("—")),e.value("boot").toString(QStringLiteral("—")),e.value("status").toString(QStringLiteral("—")),metric("capacity_pct",QStringLiteral(" %")),metric("energy_wh",QStringLiteral(" Wh")),metric("power_w",QStringLiteral(" W"))));
        capacity_->addTopLevelItem(item);
    }
    if (cap.size() >= 2) {
        const QJsonObject a = cap.first().toObject(), z = cap.last().toObject();
        const double fa = a.value(QStringLiteral("full")).toDouble(), fz = z.value(QStringLiteral("full")).toDouble();
        const qint64 days = QDate::fromString(a.value(QStringLiteral("d")).toString(), Qt::ISODate).daysTo(QDate::fromString(z.value(QStringLiteral("d")).toString(), Qt::ISODate));
        const double lost = fa > 0 ? 100 * (fa - fz) / fa : 0;
        wear_->setText(tr("Since %1 (%2 days): <b>%3%</b> of the full charge %4.")
                           .arg(a.value(QStringLiteral("d")).toString()).arg(days).arg(std::abs(lost), 0, 'f', 1)
                           .arg(lost >= 0 ? QStringLiteral("lost") : QStringLiteral("regained (recalibration)")));
    } else {
        wear_->setText(QStringLiteral("<span style='color:%1'>One sample per day the app runs; the trend shows after the second day.</span>").arg(theme::MUTED));
    }
    QVector<LineChart::Point> health;
    for (const QJsonValue &v : cap) {
        const QJsonObject e = v.toObject();
        const double design = e.value(QStringLiteral("design")).toDouble();
        const QDate d = QDate::fromString(e.value(QStringLiteral("d")).toString(), Qt::ISODate);
        if (d.isValid()) health << LineChart::Point{double(d.toJulianDay()), design>0 && e.value("full").toDouble()>0 ? 100 * e.value("full").toDouble() / design : std::numeric_limits<double>::quiet_NaN(), d.toString(Qt::ISODate)};
    }
    healthChart_->setPoints(health, QStringLiteral(" %"));

    refreshDrains();
}

void BatteryPage::refreshDrains() {
    drains_->clear();
    const QJsonArray dr = data_.value(QStringLiteral("ac_drain")).toArray();
    for (int i = dr.size() - 1; i >= 0; --i) {
        const QJsonObject o = dr.at(i).toObject();
        QStringList loss;
        if (o["wh"].toDouble() > 0) loss << QStringLiteral("%1 Wh").arg(o["wh"].toDouble(), 0, 'f', 2);
        if (o["pct"].toInt() > 0) loss << QStringLiteral("%1%").arg(o["pct"].toInt());
        if (loss.isEmpty()) continue;
        drains_->addTopLevelItem(new QTreeWidgetItem({
            QDateTime::fromMSecsSinceEpoch(o["t"].toInteger()).toString(QStringLiteral("yyyy-MM-dd HH:mm")),
            diagsrc::duration(o["sec"].toInteger()), loss.join(QStringLiteral(" · ")), o["scene"].toString()}));
    }
    if (!drains_->topLevelItemCount())
        drains_->addTopLevelItem(new QTreeWidgetItem({tr("No battery drop recorded on the adapter."), QString(), QString(), QString()}));
}

// Charge mode is a direct firmware read, including after a successful write.
// Keep one worker across rapid close/reopen cycles and discard its old result.
void BatteryPage::refreshAdvice() {
    if (!session_) return;
    if (advicePending_) {
        adviceAgain_ = true;
        return;
    }
    adviceAgain_ = false;
    advicePending_ = true;
    longLife_->hide();
    QPointer<BatteryPage> self(this);
    std::weak_ptr<QObject> session = session_;
    QThreadPool::globalInstance()->start([self, session] {
        const QString path = session.expired() ? QString() : chargeFile();
        const auto cm = session.expired() ? batteryadvice::ChargeModes{} : readChargeModes(path);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, session, path, cm] {
            if (!self) return;
            self->advicePending_ = false;
            if (session.expired() || self->adviceAgain_) {
                self->refreshAdvice();
                return;
            }
            self->chargeFile_ = path;
            const QJsonObject days = self->data_.value(QStringLiteral("ac_days")).toObject();
            const batteryadvice::Advice adv = batteryadvice::evaluate(days, QDate::currentDate(), cm.modes, cm.current);
            self->longLife_->setVisible(adv.show);
            if (adv.show) {
                self->advice_->setText(tr("On the charger %1 h in the last %2 days, %3 % of it at full charge. Long_Life stops charging around 80 %, "
                                    "which spares the battery while it is mostly plugged in.")
                                     .arg(adv.acHours, 0, 'f', 0).arg(batteryadvice::WINDOW_DAYS).arg(adv.fullShare * 100, 0, 'f', 0));
            } else {
                self->advice_->setText(tr("On the charger %1 h in the last %2 days.").arg(adv.acHours, 0, 'f', 0).arg(batteryadvice::WINDOW_DAYS));
            }
        }, Qt::QueuedConnection);
    });
}
