#include "pageparts.h"
#include "operationevents.h"
#include "glyphs.h"
#include "privileged.h"
#include "consolelog.h"
#include "insights.h"
#include "coolingpage.h"
#include "coolcompare.h"
#include "charts.h"
#include "theme.h"
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>
#include <limits>
#include "profilediff.h"

// Fan max test: the fans are read for FAN_WAIT_S before they go to maximum, then FAN_SPIN_S at maximum.
static constexpr int FAN_WAIT_S = 5;
static constexpr int FAN_SPIN_S = 30;
#ifdef CENTURION_COOLING_TEST
static constexpr int FAN_SECOND_MS = 200;  // the fan test's own seconds, shorter in its test
#else
static constexpr int FAN_SECOND_MS = 1000;
#endif
static constexpr int FAN_TICK_MS = 2 * FAN_SECOND_MS;
// After the maximum is requested, the hardware must report every target at maximum within this time.
static constexpr int FAN_CONFIRM_S = 10;

static QString toolPath() {
    const QString p = QStandardPaths::findExecutable(QStringLiteral("centurion-cooltest"));
    return p.isEmpty() ? QStringLiteral("/usr/bin/centurion-cooltest") : p;
}

static QLabel *muted(const QString &t) {
    auto *l = new QLabel(t);
    l->setWordWrap(true);
    l->setProperty("tone", "muted");
    return l;
}

/// The value of reason `code` in an assessment (NaN when the assessment does not list it).
static double reason(const QJsonObject &a, const char *code) {
    for (const QJsonValue &v : a.value(QStringLiteral("reasons")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("code")).toString() == QLatin1String(code)) return o.value(QStringLiteral("value")).toDouble();
    }
    return std::nan("");
}

namespace coolingreminder {

// The same place the tool uses: $XDG_STATE_HOME/centurion, else ~/.local/state/centurion.
QString storePath() {
    const QString base = qEnvironmentVariableIsEmpty("XDG_STATE_HOME") ? QDir::homePath() + QStringLiteral("/.local/state")
                                                                       : qEnvironmentVariable("XDG_STATE_HOME");
    return base + QStringLiteral("/centurion/cooling.json");
}

QString settingsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/centurion/gui.ini");
}

qint64 lastCleanRun(const QByteArray &store) {
    qint64 newest = 0;
    for (const QJsonValue &v : QJsonDocument::fromJson(store).object().value(QStringLiteral("runs")).toArray()) {
        const QJsonObject r = v.toObject();
        if (!r.value(QStringLiteral("noisy")).toBool()) newest = std::max(newest, qint64(r.value(QStringLiteral("t")).toDouble()));
    }
    return newest;
}

bool reminderDue(qint64 lastClean, qint64 lastReminder, qint64 now, int days) {
    constexpr qint64 DAY = 86400;
    if (days <= 0 || lastClean <= 0) return false;  // off, or no clean run to be overdue
    if (now - lastClean < qint64(days) * DAY) return false;
    return lastReminder <= 0 || now - lastReminder >= 7 * DAY;
}

}  // namespace coolingreminder

QString CoolingPage::verdictText(const QJsonObject &a, double limitC) {
    const QString level = a.value(QStringLiteral("level")).toString();
    const double dTemp = a.value(QStringLiteral("d_temp")).toDouble();
    QString t;
    if (level == QLatin1String("inconclusive")) {
        if (!std::isnan(reason(a,"duration_mismatch"))) return tr("Test durations differ or were not recorded. Repeat with the same duration before comparing cooling.");
        if (!std::isnan(reason(a, "noisy")))
            return tr("Other programs were using the CPU during the test, so this run cannot be compared with the baseline. "
                      "Close them and run the test again.");
        return tr("The laptop started this test %1 °C warmer than it did at the baseline (a warmer room, or it had not cooled down). "
                  "Let it rest and run the test again.").arg(reason(a, "warm_start"), 0, 'f', 0);
    }
    if (level == QLatin1String("ok")) t = tr("Cooling is as good as the baseline: the same load runs at about the same temperature.");
    else if (level == QLatin1String("better"))
        t = tr("Cooling is better than the baseline (%1 °C). If you have just cleaned the laptop, press \"Use the latest run as baseline\".")
                .arg(dTemp, 0, 'f', 1);
    else if (level == QLatin1String("watch"))
        t = tr("Cooling is slightly weaker than the baseline. Repeat the test in a few weeks; if it keeps drifting, clean the vents and fans.");
    else
        t = tr("Cooling is clearly weaker than the baseline. Dust in the heat sink and fans, or dried-out thermal paste, are the usual causes: "
               "clean the vents and fans first, and re-paste only if the difference stays.");
    QStringList facts;
    if (level == QLatin1String("warn") || level == QLatin1String("watch")) {
        if (!std::isnan(reason(a, "temp_up"))) facts << tr("%1 °C hotter at the same load").arg(reason(a, "temp_up"), 0, 'f', 1);
        if (!std::isnan(reason(a, "clock_down"))) facts << tr("clock %1 % lower").arg(reason(a, "clock_down"), 0, 'f', 0);
        if (!std::isnan(reason(a, "fan_up"))) facts << tr("fans %1 % faster").arg(reason(a, "fan_up"), 0, 'f', 0);
        if (!std::isnan(reason(a, "fan_split")))
            facts << tr("the fans spin %1 points further apart than at the baseline (one of them is slower)").arg(reason(a, "fan_split"), 0, 'f', 0);
        if (!facts.isEmpty()) t += QLatin1Char(' ') + facts.join(QStringLiteral(", ")) + QLatin1Char('.');
        if (!std::isnan(reason(a, "fan_up"))) t += QLatin1Char(' ') + tr("(If you changed the fan curve since the baseline, ignore the fan figure.)");
    }
    if (a.value(QStringLiteral("pinned")).toBool())
        t += QLatin1Char(' ') + tr("The firmware holds the CPU at its %1 °C temperature target, so the temperature cannot rise further: the clock is what shows weaker cooling.")
                                     .arg(limitC, 0, 'f', 0);
    return t;
}

QString CoolingPage::fanMaxText(const QJsonObject &r, bool *warn) {
    if (warn) *warn = false;
    if (!r.value(QStringLiteral("ok")).toBool()) return r.value(QStringLiteral("error")).toString(tr("The fan test failed."));
    // Peaks and drops are keyed by fan identity; fans are numbered in identity order.
    const QJsonObject peaks = r.value(QStringLiteral("peaks")).toObject();
    const QStringList ids = peaks.keys();
    QStringList rpm;
    for (const QString &id : ids) rpm << tr("%1 rpm").arg(qRound(peaks.value(id).toDouble()));
    const QString head = tr("Peak speed at maximum: %1.").arg(rpm.join(QStringLiteral(" · ")));
    if (r.value(QStringLiteral("baseline")).toBool())
        return head + QLatin1Char(' ') + tr("Saved as the baseline for these firmware settings. Run the test again after cleaning to compare.");
    if (warn) *warn = r.value(QStringLiteral("warn")).toBool();
    const double limit = r.value(QStringLiteral("warn_pct")).toDouble(8);
    const QJsonObject drops = r.value(QStringLiteral("drops_pct")).toObject();
    QStringList low;
    for (int i = 0; i < ids.size(); ++i)
        if (drops.value(ids.at(i)).toDouble() >= limit)
            low << tr("fan %1 peaks %2 % under its baseline").arg(i + 1).arg(qRound(drops.value(ids.at(i)).toDouble()));
    if (low.isEmpty()) return head + QLatin1Char(' ') + tr("No fan peaks more than %1 % under its baseline.").arg(qRound(limit));
    return head + QLatin1Char(' ')
           + tr("Weaker than the baseline: %1. Dust in that fan or a blocked air path is the usual cause: clean the vents and the fan, then repeat the test.")
                 .arg(low.join(QStringLiteral(", ")));
}

CoolingPage::CoolingPage(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 6, 8, 6);
    root->setSpacing(6);

    auto *intro = muted(tr("Puts a fixed load on every CPU thread for a few minutes and records the temperature, fan speed and clock. "
                             "The first clean run becomes the baseline; later runs are compared with it, so dust in the fans or dried-out thermal paste "
                             "show up as a hotter die, louder fans or lower clocks. Results are only compared under the same firmware settings (below)."));
    root->addWidget(intro);
    context_ = new QLabel;
    context_->setTextFormat(Qt::RichText);
    context_->setWordWrap(true);
    root->addWidget(context_);

    auto *row = new QHBoxLayout;
    run_ = new QPushButton(tr("Run cooling test"));
    glyphs::button(run_, "play");
    run_->setToolTip(tr("Loads every CPU thread for the chosen time (after a short cool-down). The fans will run loud."));
    cancel_ = new QPushButton(tr("Cancel"));
    glyphs::button(cancel_, "stop");
    cancel_->setVisible(false);
    length_ = new QComboBox;
    length_->addItem(tr("2 minutes (short)"), 120);
    length_->addItem(tr("4 minutes (recommended)"), 240);
    length_->addItem(tr("8 minutes (thorough)"), 480);
    glyphs::items(length_, {"clock", "clock", "clock"});
    length_->setCurrentIndex(1);
    length_->setToolTip(tr("Use the same length every time you compare."));
    fanMax_ = new QPushButton(tr("Fan max test…"));
    glyphs::button(fanMax_, "fan");
    fanMax_->setToolTip(tr("Puts every fan at maximum for %1 seconds to measure its peak speed. The fans go back to their Home-tab setting afterwards.")
                            .arg(FAN_SPIN_S));
    fanMax_->setEnabled(false);
    row->addWidget(run_);
    row->addWidget(cancel_);
    row->addWidget(length_);
    row->addWidget(fanMax_);
    auto *pareto = new QPushButton(tr("Pareto Lab…"));
    glyphs::button(pareto, "curve");
    pareto->setToolTip(tr("Compare clean test runs under the same context and duration; no hardware writes."));
    connect(pareto, &QPushButton::clicked, this, [this] {
        const QJsonObject store = QJsonDocument::fromJson([&] { QFile f(coolingreminder::storePath());
            return f.open(QIODevice::ReadOnly) && f.size() < (2LL << 20) ? f.readAll() : QByteArray(); }()).object();
        insights::show(this, tr("Fan / Temperature Pareto Lab"), insights::pareto(store.value("runs").toArray()));
    });
    row->addWidget(pareto);
    row->addStretch(1);
    fanTimer_ = new QTimer(this);
    fanTimer_->setInterval(FAN_TICK_MS);
    connect(fanTimer_, &QTimer::timeout, this, &CoolingPage::fanTick);
    root->addLayout(row);

    bar_ = new QProgressBar;
    bar_->setVisible(false);
    root->addWidget(bar_);
    live_ = new QLabel;
    live_->setTextFormat(Qt::RichText);
    root->addWidget(live_);

    verdict_ = new QLabel;
    verdict_->setObjectName(QStringLiteral("coolBanner"));
    verdict_->setWordWrap(true);
    verdict_->setVisible(false);
    root->addWidget(verdict_);

    // The steady temperature of each clean run under these settings, by day (shown from two runs on).
    trend_ = new LineChart;
    trend_->setFixedHeight(120);
    trend_->setVisible(false);
    root->addWidget(trend_);

    table_ = new QTreeWidget;
    table_->setColumnCount(7);
    table_->setHeaderLabels({tr("Date"), tr("CPU Temperature"), tr("Fan"), tr("Clock"), tr("Started at"), tr("Compared with the Baseline"), tr("Duration (s)")});
    table_->setRootIsDecorated(false);
    table_->setAlternatingRowColors(true);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    for (int i = 0; i < 5; ++i) table_->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    table_->header()->setStretchLastSection(true);
    root->addWidget(table_, 1);

    auto *foot = new QHBoxLayout;
    baseline_ = new QPushButton(tr("Use the latest run as baseline"));
    glyphs::button(baseline_, "star");
    baseline_->setToolTip(tr("Make the newest clean run the reference for these firmware settings, e.g. after cleaning the fans."));
    forget_ = new QPushButton(tr("Forget results for these settings"));
    glyphs::button(forget_, "trash");
    compare_ = new QPushButton(tr("Compare two runs"));
    glyphs::button(compare_, "compare");
    compare_->setToolTip(tr("Select two runs (e.g. one per fan curve) to see temperature, fan speed, time at the temperature limit and "
                            "clock (the work done) side by side. Only runs under the same settings, both clean, with the same length "
                            "and a similar starting temperature are compared."));
    foot->addWidget(compare_);
    foot->addStretch(1);
    foot->addWidget(baseline_);
    foot->addWidget(forget_);
    root->addLayout(foot);
    auto *remind = new QHBoxLayout;
    remindDays_ = new QSpinBox;
    remindDays_->setRange(0, 3650);
    remindDays_->setSpecialValueText(tr("off"));
    remindDays_->setSuffix(tr(" days"));
    remindDays_->setValue(QSettings(coolingreminder::settingsPath(), QSettings::IniFormat).value(QStringLiteral("cooling/remind_days"), 120).toInt());
    remindDays_->setToolTip(tr("A tray notification when the newest clean test is older than this, at most once a week. Off: no reminders."));
    remind->addWidget(new QLabel(tr("Remind me when the newest clean test is older than")));
    remind->addWidget(remindDays_);
    remind->addStretch(1);
    root->addLayout(remind);
    auto *fair = muted(tr("For a fair comparison: plug in the charger, leave the fans on Auto, close other programs, use the same room and the same test length. "
                             "A changed power limit or temperature target starts a new baseline, since it changes how much heat the load makes."));
    root->addWidget(fair);

    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        forget_->setObjectName(QStringLiteral("btnDanger"));
        remind->insertStretch(0, 1);
        centred({context_, live_, verdict_});
        for (QLabel *l : findChildren<QLabel *>(QString(), Qt::FindDirectChildrenOnly)) if (l->wordWrap()) l->setAlignment(Qt::AlignCenter);
        // "(below)" points the wrong way from here, in every language the last bracket of the text.
        const QString words = intro->text();
        if (const qsizetype open = words.lastIndexOf(QLatin1Char('(')), close = words.lastIndexOf(QLatin1Char(')')); open > 0 && close > open)
            intro->setText(QString(words).remove(open - 1, close - open + 2));
        // Short names, so that the bar keeps one line; the tooltips say the whole of it.
        for (QPushButton *key : {baseline_, forget_}) key->setToolTip(key->toolTip().isEmpty() ? key->text() : key->text() + QLatin1Char('\n') + key->toolTip());
        baseline_->setText(tr("Set as Baseline"));
        forget_->setText(tr("Forget Results"));
        root->insertWidget(root->indexOf(fair), intro);  // the settings and the verdict lead, the explanations follow the table
        finish(root, new ActionBar(strip({forget_, baseline_}), new Keys(length_, primary(run_), fanMax_), strip({cancel_, pareto, compare_})));
    }
    connect(run_, &QPushButton::clicked, this, &CoolingPage::start);
    connect(compare_, &QPushButton::clicked, this, &CoolingPage::compareSelected);
    connect(fanMax_, &QPushButton::clicked, this, &CoolingPage::fanMaxStart);
    connect(cancel_, &QPushButton::clicked, this, [this] {
        if (fanTesting_) fanStop(true);
        else if (proc_) proc_->kill();
    });
    connect(baseline_, &QPushButton::clicked, this, [this] {
        tool({QStringLiteral("baseline")}, [this](const QJsonObject &o) {
            if (!o.value(QStringLiteral("ok")).toBool()) QMessageBox::information(this, tr("Cooling"), o.value(QStringLiteral("error")).toString());
            refresh();
        });
    });
    connect(forget_, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, tr("Cooling"), tr("Forget every cooling and fan test result stored for the current firmware settings?")) != QMessageBox::Yes) return;
        tool({QStringLiteral("forget")}, [this](const QJsonObject &) { verdict_->setVisible(false); refresh(); });
    });
    connect(remindDays_, &QSpinBox::valueChanged, this, [](int days) {
        QSettings(coolingreminder::settingsPath(), QSettings::IniFormat).setValue(QStringLiteral("cooling/remind_days"), days);
    });
}

CoolingPage::~CoolingPage() {
    // A pending status query can finish during child destruction, after the
    // labels its callback updates have gone away. Include short jobs too.
    for (auto *job : findChildren<QProcess *>(QString(), Qt::FindDirectChildrenOnly)) {
        job->disconnect(this);
        if (job->state() != QProcess::NotRunning) {
            job->kill();
            job->waitForFinished(2000);
        }
    }
}

void CoolingPage::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    if (!proc_) refresh();
}

void CoolingPage::tool(const QStringList &args, const std::function<void(const QJsonObject &)> &done) {
    if (privileged::coSearchActive()) return;
    auto *p = new QProcess(this);
    consolelog::watch(p);
    connect(p, &QProcess::finished, this, [p, done](int, QProcess::ExitStatus) {
        const QList<QByteArray> lines = p->readAllStandardOutput().trimmed().split('\n');
        const QJsonObject o = QJsonDocument::fromJson(lines.isEmpty() ? QByteArray() : lines.last()).object();
        p->deleteLater();
        done(o);
    });
    connect(p, &QProcess::errorOccurred, this, [p, done](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        p->deleteLater();
        done(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), tr("centurion-cooltest not found")}});
    });
    p->start(toolPath(), args);
}

void CoolingPage::refresh() {
    tool({QStringLiteral("status")}, [this](const QJsonObject &o) { fillStatus(o); });
}

/// Label of a context field that `centurion-cooltest status` reports as changed.
static QString fieldName(const QString &f) {
    if (f == QLatin1String("profile")) return CoolingPage::tr("power profile");
    if (f == QLatin1String("power")) return CoolingPage::tr("power source");
    if (f == QLatin1String("ppt_pl1_spl")) return QStringLiteral("PL1");
    if (f == QLatin1String("ppt_pl2_sppt")) return QStringLiteral("PL2");
    if (f == QLatin1String("ppt_pl3_fppt")) return QStringLiteral("PL3");
    if (f == QLatin1String("cpu_temp")) return CoolingPage::tr("temperature target");
    if (f == QLatin1String("threads")) return CoolingPage::tr("CPU threads");
    if (f == QLatin1String("load_rev")) return CoolingPage::tr("test version");
    return f;
}

static QString fw(const QJsonObject &limits, const char *k) {
    return limits.contains(QLatin1String(k)) ? QString::number(limits.value(QLatin1String(k)).toInt()) : QStringLiteral("–");
}

void CoolingPage::fillStatus(const QJsonObject &s) {
    table_->clear();
    if (!s.value(QStringLiteral("ok")).toBool()) {
        context_->setText(tr("Could not read the cooling status: %1").arg(s.value(QStringLiteral("error")).toString(tr("centurion-cooltest failed"))));
        run_->setEnabled(false);
        return;
    }
    limitC_ = s.value(QStringLiteral("limit_c")).toDouble(95);
    const QJsonObject c = s.value(QStringLiteral("context")).toObject();
    const QJsonObject lim = c.value(QStringLiteral("limits")).toObject();
    const QString power = c.value(QStringLiteral("power")).toString();
    const QString powerText = power == QLatin1String("ac") ? tr("on AC") : power == QLatin1String("battery") ? tr("on battery") : tr("power source unknown");
    QString line = tr("<b>Compared under:</b> power profile %1 · %2 · PL1 / PL2 / PL3 %3 / %4 / %5 W")
                       .arg(c.value(QStringLiteral("profile")).toString(QStringLiteral("?")).toHtmlEscaped(), powerText, fw(lim, "ppt_pl1_spl"),
                            fw(lim, "ppt_pl2_sppt"), fw(lim, "ppt_pl3_fppt"));
    line += lim.contains(QStringLiteral("cpu_temp")) ? tr(" · temperature target %1 °C").arg(fw(lim, "cpu_temp"))
                                                      : tr(" · no firmware temperature target (assuming %1 °C)").arg(limitC_, 0, 'f', 0);
    context_->setText(line);

    const bool sensor = s.value(QStringLiteral("has_sensor")).toBool();
    run_->setEnabled(sensor && !proc_);
    fanMax_->setEnabled(bool(fans_.allMax) && s.value(QStringLiteral("fans")).toInt() > 0 && !proc_ && !fanTesting_ && !fanRestoring_);
    if (!sensor) live_->setText(tr("<span style='color:%1'>No CPU temperature sensor found (k10temp / zenpower / coretemp), so the test cannot run.</span>").arg(theme::WARN));

    const QJsonObject base = s.value(QStringLiteral("baseline")).toObject();
    const QJsonArray runs = s.value(QStringLiteral("runs")).toArray();
    const auto showNumber=[](const QJsonObject &r,const char *key,int decimals,double factor=1.0,const QString &unit={}) {
        const auto v=r.value(QLatin1String(key));return v.isDouble()&&std::isfinite(v.toDouble())?QString::number(v.toDouble()*factor,'f',decimals)+unit:QStringLiteral("—");
    };
    bool anyClean = false;
    for (int i = runs.size() - 1; i >= 0; --i) {
        const QJsonObject r = runs.at(i).toObject();
        auto *it = new QTreeWidgetItem(table_);
        it->setText(0, QDateTime::fromSecsSinceEpoch(qint64(r.value(QStringLiteral("t")).toDouble())).toString(QStringLiteral("yyyy-MM-dd HH:mm")));
        it->setText(1, showNumber(r,"steady_temp",1,1,QStringLiteral(" °C")));
        it->setText(2, showNumber(r,"fan_rpm",0,1,QStringLiteral(" rpm")));
        it->setText(3, showNumber(r,"mhz",2,0.001,QStringLiteral(" GHz")));
        it->setText(4, showNumber(r,"start_temp",0,1,QStringLiteral(" °C")));
        it->setText(6,showNumber(r,"secs",0));it->setToolTip(0,profilediff::display(r.value("ctx")));
        it->setData(0, Qt::UserRole, r.toVariantMap());
        const bool noisy = r.value(QStringLiteral("noisy")).toBool();
        if (!noisy) anyClean = true;
        if (r.value(QStringLiteral("baseline")).toBool()) it->setText(5, tr("baseline"));
        else if (noisy) it->setText(5, tr("other programs were busy: not compared"));
        else if (!base.isEmpty() && r.value("secs").isDouble() && r.value("secs")==base.value("secs") && r.value("steady_temp").isDouble() && base.value("steady_temp").isDouble())
            it->setText(5, tr("%1 °C").arg(QString::asprintf("%+.1f", r.value(QStringLiteral("steady_temp")).toDouble() - base.value(QStringLiteral("steady_temp")).toDouble())));
        else if(!base.isEmpty()) it->setText(5,tr("Duration or measurement not comparable"));
    }
    // Runs under other settings: listed greyed with what differs, never compared (the table used to hide them).
    const QJsonArray others = s.value(QStringLiteral("others")).toArray();
    for (const QJsonValue &v : others) {
        const QJsonObject r = v.toObject();
        auto *it = new QTreeWidgetItem(table_);
        it->setText(0, QDateTime::fromSecsSinceEpoch(qint64(r.value(QStringLiteral("t")).toDouble())).toString(QStringLiteral("yyyy-MM-dd HH:mm")));
        it->setText(1, showNumber(r,"steady_temp",1,1,QStringLiteral(" °C")));
        it->setText(2, showNumber(r,"fan_rpm",0,1,QStringLiteral(" rpm")));
        it->setText(3, showNumber(r,"mhz",2,0.001,QStringLiteral(" GHz")));
        it->setText(4, showNumber(r,"start_temp",0,1,QStringLiteral(" °C")));
        it->setText(6,showNumber(r,"secs",0));it->setToolTip(0,profilediff::display(r.value("ctx")));
        it->setData(0, Qt::UserRole, r.toVariantMap());
        QStringList diff;
        for (const QJsonValue &d : r.value(QStringLiteral("differs")).toArray()) {
            const QJsonObject o = d.toObject();
            const auto val = [](const QJsonValue &x) { return x.isNull() || x.isUndefined() ? QStringLiteral("–") : x.toVariant().toString(); };
            diff << QStringLiteral("%1 %2 → %3").arg(fieldName(o.value(QStringLiteral("field")).toString()), val(o.value(QStringLiteral("then"))), val(o.value(QStringLiteral("now"))));
        }
        it->setText(5, tr("other settings, not compared: %1").arg(diff.join(QStringLiteral(", "))));
        it->setToolTip(5, it->text(5));
        for (int col = 0; col < 7; ++col) it->setForeground(col, QColor(QString::fromLatin1(theme::MUTED)));
    }
    baseline_->setEnabled(anyClean);
    forget_->setEnabled(!runs.isEmpty());

    // Trend: the steady temperature of each clean run, by day since the first one (the store keeps runs oldest first).
    const double t0 = runs.isEmpty() ? 0.0 : runs.first().toObject().value(QStringLiteral("t")).toDouble();
    QVector<LineChart::Point> points;
    for (const QJsonValue &v : runs) {
        const QJsonObject r = v.toObject();
        if (r.value(QStringLiteral("noisy")).toBool()) continue;
        const double t = r.value(QStringLiteral("t")).toDouble(), temp = r.value(QStringLiteral("steady_temp")).toDouble(std::numeric_limits<double>::quiet_NaN());
        if(t<=0) continue;
        points << LineChart::Point{(t - t0) / 86400.0, temp,
                                   QDateTime::fromSecsSinceEpoch(qint64(t)).toString(QStringLiteral("yyyy-MM-dd")) + QStringLiteral(" · ") + tr("%1 °C").arg(temp, 0, 'f', 1)};
    }
    trend_->setPoints(points, QStringLiteral("°C"));
    trend_->setVisible(points.size() >= 2);

    if (s.contains(QStringLiteral("assessment"))) {
        const QJsonObject a = s.value(QStringLiteral("assessment")).toObject();
        const QString lv = a.value(QStringLiteral("level")).toString();
        showVerdict(verdictText(a, limitC_), lv == QLatin1String("warn") ? theme::DANGER : lv == QLatin1String("watch") || lv == QLatin1String("inconclusive") ? theme::WARN
                                                                                       : theme::OK);
    } else if (!runs.isEmpty() && !base.isEmpty()) {
        showVerdict(tr("This is the baseline for these firmware settings. Run the test again in a few weeks, and after cleaning, to compare."), theme::INFO);
    } else if (runs.isEmpty() && !others.isEmpty()) {
        showVerdict(tr("No test under the current settings yet. The earlier runs (grey) were made under other settings, so they are kept but not "
                       "compared; the next run starts a baseline for these settings."), theme::INFO);
    } else {
        verdict_->setVisible(false);
    }
}

void CoolingPage::showVerdict(const QString &text, const char *color) {
    verdict_->setText(text);
    verdict_->setStyleSheet(theme::banner(color, QStringLiteral("#coolBanner")));
    verdict_->setVisible(true);
}

void CoolingPage::setRunning(bool on) {
    run_->setEnabled(!on);
    fanMax_->setEnabled(!on && fanMax_->isEnabled());
    length_->setEnabled(!on);
    baseline_->setEnabled(!on && baseline_->isEnabled());
    forget_->setEnabled(!on && forget_->isEnabled());
    cancel_->setVisible(on);
    bar_->setVisible(on);
}

void CoolingPage::start() {
    if (privileged::coSearchActive()) return;
    if (proc_ || fanTesting_ || fanRestoring_) return;
    verdict_->setVisible(false);
    live_->clear();
    buf_.clear();
    proc_ = new QProcess(this);
    consolelog::watch(proc_);
    operations::notifyChanged();
    proc_->setProcessChannelMode(QProcess::SeparateChannels);
    connect(proc_, &QProcess::readyReadStandardOutput, this, &CoolingPage::onOutput);
    connect(proc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        finished(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), tr("centurion-cooltest not found")}});
    });
    connect(proc_, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
        onOutput();
        if (!proc_) return;  // the result line was handled
        // A killed or crashed tool never printed its result line.
        finished(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), tr("The test was stopped.")}});
    });
    setRunning(true);
    bar_->setRange(0, 0);  // busy until the tool reports its first progress
    live_->setText(tr("Cooling down before the test…"));
    proc_->start(toolPath(), {QStringLiteral("run"), QStringLiteral("--seconds"), QString::number(length_->currentData().toInt())});
}

void CoolingPage::onOutput() {
    if (!proc_) return;
    buf_ += proc_->readAllStandardOutput();
    int nl;
    while ((nl = buf_.indexOf('\n')) >= 0) {
        const QJsonObject o = QJsonDocument::fromJson(buf_.left(nl)).object();
        buf_.remove(0, nl + 1);
        if (o.contains(QStringLiteral("phase"))) {
            if (o.value(QStringLiteral("phase")).toString() == QLatin1String("load")) {
                const int total = o.value(QStringLiteral("total")).toInt(), el = qRound(o.value(QStringLiteral("elapsed")).toDouble());
                bar_->setRange(0, total);
                bar_->setValue(el);
                bar_->setFormat(tr("%1 / %2 s").arg(el).arg(total));
                QStringList p{tr("CPU %1 °C").arg(o.value(QStringLiteral("temp")).toDouble(), 0, 'f', 0)};
                if (!o.value(QStringLiteral("fan")).isNull()) p << tr("fan %1 rpm").arg(qRound(o.value(QStringLiteral("fan")).toDouble()));
                if (!o.value(QStringLiteral("mhz")).isNull()) p << tr("%1 GHz").arg(o.value(QStringLiteral("mhz")).toDouble() / 1000.0, 0, 'f', 2);
                live_->setText(tr("Testing: %1").arg(p.join(QStringLiteral(" · "))));
            }
        } else if (o.contains(QStringLiteral("ok"))) {
            const QJsonObject r = o;
            buf_.clear();
            finished(r);
            return;
        }
    }
}

void CoolingPage::finished(const QJsonObject &o) {
    QProcess *p = proc_;
    proc_ = nullptr;
    operations::notifyChanged();
    if (p) {
        p->disconnect(this);
        // The result line can arrive a moment before the process has exited.
        if (p->state() == QProcess::NotRunning) p->deleteLater();
        else connect(p, &QProcess::finished, p, &QObject::deleteLater);
    }
    setRunning(false);
    live_->clear();
    if (!o.value(QStringLiteral("ok")).toBool()) {
        // Show the reason after the status refresh, which would otherwise hide the banner again.
        const QString err = o.value(QStringLiteral("error")).toString(tr("The test failed."));
        tool({QStringLiteral("status")}, [this, err](const QJsonObject &s) { fillStatus(s); showVerdict(err, theme::WARN); });
        return;
    }
    // Table and verdict come from the stored runs (the tool's own answer carries the same assessment).
    refresh();
}

void CoolingPage::setFanControls(const FanControls &controls) {
    fans_ = controls;
    refresh();
}

void CoolingPage::fanMaxStart() {
    if (privileged::coSearchActive()) return;
    if (!fans_.allMax || fanTesting_ || fanRestoring_ || proc_) return;
    if (QMessageBox::question(this, tr("Fan max test"),
            tr("All fans will run at maximum speed for %1 seconds, so they will be loud. Afterwards they go back to their Home-tab setting. "
               "The peak speed of each fan is compared with its baseline.").arg(FAN_SPIN_S)) != QMessageBox::Yes)
        return;
    const auto run = ++fanRun_;
    fanMaxed_ = false;
    fanTesting_ = true;  // blocks a second start while the context key is read
    operations::notifyChanged();
    verdict_->setVisible(false);
    setRunning(true);
    // The result belongs to the settings the test starts under; the tool refuses it if they change.
    tool({QStringLiteral("status")}, [this, run](const QJsonObject &s) {
        if (!fanTesting_ || run != fanRun_) return;
        fanKey_ = s.value(QStringLiteral("key")).toString();
        fanExpectedCount_ = s.value(QStringLiteral("fans")).toInt();
        fanExpectedIds_.clear();
        for (const auto &v : s.value(QStringLiteral("fan_ids")).toArray())
            if (!v.toString().isEmpty()) fanExpectedIds_.insert(v.toString());
        if (fanKey_.isEmpty() || fanExpectedCount_ <= 0) {
            fanTesting_ = false;
            operations::notifyChanged();
            setRunning(false);
            showVerdict(tr("The current settings could not be read; the fan test was not started."), theme::WARN);
            return;
        }
        fanBegin();
    });
}

void CoolingPage::fanBegin() {
    fanPrev_ = fans_.targets();
    if (fanPrev_.isEmpty() || std::any_of(fanPrev_.cbegin(), fanPrev_.cend(), [](const auto &p) { return p.second < 0; })) {
        fanTesting_ = false;
        operations::notifyChanged();
        setRunning(false);
        // The status refresh enables the buttons again; on its own it would hide the banner.
        tool({QStringLiteral("status")}, [this](const QJsonObject &s) {
            fillStatus(s);
            showVerdict(tr("The previous fan targets could not be verified; the fan test was not started."), theme::WARN);
        });
        return;
    }
    fanPrevMax_ = fans_.maxMode();
    fanPeaks_.clear();
    fanFailure_.clear();
    fanConfirmedAt_ = -1;
    fanMaxed_ = false;
    fanReading_ = false;
    bar_->setRange(0, FAN_WAIT_S + FAN_SPIN_S);
    fanClock_.start();
    fanTimer_->start();
    fanTick();
}

// Every FAN_TICK_MS: the fans are read (the reading is the tool's, as the user); after FAN_WAIT_S the fans are
// asked to go to maximum. Peaks count only once the targets read back at maximum, for FAN_SPIN_S from then on.
// A refused request or no confirmation within FAN_CONFIRM_S ends the test without a reference.
void CoolingPage::fanTick() {
    if (!fanTesting_) return;
    const int el = int(fanClock_.elapsed() / FAN_SECOND_MS);
    if (fanConfirmedAt_ >= 0 && (!fans_.allAtMax || !fans_.allAtMax())) {
        fanFailure_ = tr("Maximum fan target was lost. No reference was stored.");
        fanStop(false); return;
    }
    const int end = fanConfirmedAt_ >= 0 ? fanConfirmedAt_ + FAN_SPIN_S : FAN_WAIT_S + FAN_SPIN_S;
    bar_->setRange(0, end);
    bar_->setValue(qMin(el, end));
    bar_->setFormat(tr("%1 / %2 s").arg(el).arg(end));
    if (fanConfirmedAt_ >= 0 && el >= end) { fanStop(false); return; }
    if (el >= FAN_WAIT_S && !fanMaxed_) {
        fanMaxed_ = true;
        // Home's own path: the same writes as "Max all fans".
        if (!fanPrevMax_ && !(fans_.allMax && fans_.allMax())) {
            fanFailure_ = tr("The fans could not be set to maximum (the fan controls are locked or the request was refused). No reference was stored.");
            fanStop(false);
            return;
        }
    }
    if (fanMaxed_ && fanConfirmedAt_ < 0) {
        if (!fans_.busy() && fans_.allAtMax && fans_.allAtMax()) fanConfirmedAt_ = el;
        else if (el >= FAN_WAIT_S + FAN_CONFIRM_S) {
            fanFailure_ = tr("The fans did not reach their maximum target within %1 s (a write was delayed or refused). No reference was stored.").arg(FAN_CONFIRM_S);
            fanStop(false);
            return;
        }
    }
    if (fanReading_) return;
    fanReading_ = true;
    const bool counts = fanConfirmedAt_ >= 0;  // a reading requested before the confirmation never counts
    tool({QStringLiteral("fans")}, [this, counts, run = fanRun_](const QJsonObject &o) {
        if (!fanTesting_ || run != fanRun_) return;
        fanReading_ = false;
        const QJsonArray a = o.value(QStringLiteral("fans")).toArray();
        QStringList rpm;
        QSet<QString> ids;
        for (const QJsonValue &v : a) {
            const QJsonObject f = v.toObject();
            const QString id = f.value(QStringLiteral("id")).toString();
            if (id.isEmpty() || !f.value(QStringLiteral("rpm")).isDouble()) continue;
            const double r = f.value(QStringLiteral("rpm")).toDouble();
            if (r < 0) continue;
            ids.insert(id);
            rpm << QString::number(qRound(r));
            if (counts && !id.isEmpty()) fanPeaks_[id] = qMax(fanPeaks_.value(id), r);
        }
        if (ids.size() != fanExpectedCount_ || (!fanExpectedIds_.isEmpty() && ids != fanExpectedIds_)) {
            fanFailure_ = tr("The fan sensors changed or could not be read. No reference was stored.");
            fanStop(false);
            return;
        }
        if (fanExpectedIds_.isEmpty()) fanExpectedIds_ = ids;
        const QString list = rpm.join(QStringLiteral(" · "));
        live_->setText(!counts ? tr("Fans before the test: %1 rpm").arg(list) : tr("Fans at maximum: %1 rpm").arg(list));
    });
}

void CoolingPage::fanStop(bool aborted) {
    ++fanRun_;
    fanTimer_->stop();
    fanTesting_ = false;
    fanRestoring_ = true;
    operations::notifyChanged();
    live_->clear();
    // The verdict waits for the restore (true at once when the fans were never put at maximum), so it never
    // says the fans are back while a write is still pending or has failed.
    fanRestore(0, [this, aborted](bool restored) {
        fanRestoring_ = false;
        operations::notifyChanged();
        setRunning(false);
        // Shows the text after the status refresh, which would otherwise hide the banner again.
        auto show = [this, restored, run = fanRun_](const QString &text, const char *color) {
            if (run != fanRun_) return;
            const QString full = restored ? text
                : tr("The fans could not be confirmed back as they were before the test: set them on the Home tab.") + "\n\n" + text;
            const char *tone = restored ? color : theme::WARN;
            tool({QStringLiteral("status")}, [this, full, tone, run](const QJsonObject &s) { if (run == fanRun_) { fillStatus(s); showVerdict(full, tone); } });
        };
        if (aborted) {
            if (restored) show(tr("The fan test was stopped. The fans are back as they were."), theme::INFO);
            else show(tr("The fan test was stopped."), theme::WARN);
            return;
        }
        if (!fanFailure_.isEmpty()) { show(fanFailure_, theme::WARN); return; }
        if (fanPeaks_.size() != fanExpectedCount_) { show(tr("No fan speed was read during the test."), theme::WARN); return; }
        QJsonObject peaks;
        for (auto it = fanPeaks_.cbegin(); it != fanPeaks_.cend(); ++it) peaks.insert(it.key(), qRound(it.value()));
        tool({QStringLiteral("fanmax"), QStringLiteral("--key"), fanKey_, QStringLiteral("--peaks-json"),
              QString::fromUtf8(QJsonDocument(peaks).toJson(QJsonDocument::Compact))}, [show](const QJsonObject &o) {
            bool warn = false;
            const QString text = fanMaxText(o, &warn);
            show(text, !o.value(QStringLiteral("ok")).toBool() ? theme::WARN : warn ? theme::DANGER : theme::OK);
        });
    });
}

// Puts the fans back as they were before the test: all to Auto, then the fixed targets that were set. Waits
// while a Home write is still in flight (the writes are asynchronous).
void CoolingPage::fanRestore(int tries, std::function<void(bool)> done) {
    if (!fans_.allAuto || !fanMaxed_) { done(true); return; }
    if (fans_.busy() && tries < 20) {
        QTimer::singleShot(500, this, [this, tries, done] { fanRestore(tries + 1, done); });
        return;
    }
    fanMaxed_ = false;
    if (fanPrevMax_) { done(true); return; }  // they were at maximum before the test: leave them there
    fans_.allAuto();
    fanRestoreTargets(0, std::move(done));
}

void CoolingPage::fanRestoreTargets(int tries, std::function<void(bool)> done) {
    if (fans_.busy() && tries < 60) {
        QTimer::singleShot(500, this, [this, tries, done] { fanRestoreTargets(tries + 1, done); });
        return;
    }
    if (fans_.busy() || fans_.maxMode()) { done(false); return; }
    const auto targets = fans_.targets();
    if (targets.size() != fanPrev_.size() || std::any_of(targets.cbegin(), targets.cend(), [](const auto &p) { return p.second != 0; })) {
        done(false); return;
    }
    for (const auto &p : std::as_const(fanPrev_))
        if (std::none_of(targets.cbegin(), targets.cend(), [&](const auto &t) { return t.first == p.first; })) {
            done(false); return;
        }
    for (const auto &p : std::as_const(fanPrev_))
        if (p.second > 0) fans_.setTarget(p.first, p.second);
    fanCheckRestore(0, std::move(done));
}

// The writes run one helper call at a time: once they are all done, the targets read back from the
// hardware must be the ones from before the test. Still busy after 30 s, or another value: not restored.
void CoolingPage::fanCheckRestore(int tries, std::function<void(bool)> done) {
    if (fans_.busy() && tries < 60) {
        QTimer::singleShot(500, this, [this, tries, done] { fanCheckRestore(tries + 1, done); });
        return;
    }
    if (fans_.busy() || fans_.maxMode()) { done(false); return; }
    QHash<QString, int> now;
    for (const auto &p : fans_.targets()) now.insert(p.first, p.second);
    for (const auto &p : std::as_const(fanPrev_))
        if (now.value(p.first, -1) != p.second) { done(false); return; }
    done(true);
}

void CoolingPage::compareSelected() {
    const auto items = table_->selectedItems();
    if (items.size() != 2) {
        QMessageBox::information(this, tr("Compare two runs"), tr("Select exactly two runs in the table (Ctrl+click)."));
        return;
    }
    // Older run first, so the differences read "then → now".
    QJsonObject a = QJsonObject::fromVariantMap(items.at(0)->data(0, Qt::UserRole).toMap());
    QJsonObject b = QJsonObject::fromVariantMap(items.at(1)->data(0, Qt::UserRole).toMap());
    if (a.value("t").toDouble() > b.value("t").toDouble()) std::swap(a, b);
    const QString why = coolcompare::blocker(a, b);
    if (!why.isEmpty()) {
        const QString text = why == QLatin1String("context") ? tr("they were measured under different firmware settings (power profile, power source or limits)")
                           : why == QLatin1String("noisy") ? tr("other programs were busy during one of them")
                           : why == QLatin1String("duration") ? tr("they ran for different lengths")
                           : why == QLatin1String("start_temp") ? tr("they started more than %1 °C apart").arg(coolcompare::MAX_START_DIFF_C, 0, 'f', 0)
                           : tr("one of them lacks a temperature reading");
        QMessageBox::information(this, tr("Compare two runs"), tr("These runs are not compared: %1.").arg(text));
        return;
    }
    const auto d = *coolcompare::compare(a, b);
    const auto when = [](const QJsonObject &r) { return QDateTime::fromSecsSinceEpoch(qint64(r.value("t").toDouble())).toString(QStringLiteral("yyyy-MM-dd HH:mm")); };
    const auto val = [](const std::optional<double> &v, const QString &unit, int dec) { return v ? QString::asprintf("%+.*f", dec, *v) + unit : tr("not recorded"); };
    QMessageBox::information(this, tr("Compare two runs"),
        tr("<b>%1 → %2</b> (same settings, same load, start %3 °C vs %4 °C)<br><br>"
           "Steady temperature: %5<br>Peak temperature: %6<br>Fan speed: %7<br>"
           "Time at the temperature limit: %8<br>Clock (work done): %9<br><br>"
           "<span style='color:%10'>A cooler curve that costs clock or adds time at the limit is a performance trade, not a free gain. "
           "Runs before this version have no time-at-limit figure.</span>")
            .arg(when(a), when(b))
            .arg(a.value("start_temp").toDouble(), 0, 'f', 0).arg(b.value("start_temp").toDouble(), 0, 'f', 0)
            .arg(val(d.steadyTemp, tr(" °C"), 1), val(d.maxTemp, tr(" °C"), 1), val(d.fanRpm, tr(" rpm"), 0),
                 val(d.limitSecs, tr(" s"), 1), val(d.mhzPct, tr(" %"), 1), QLatin1String(theme::FG_DIM)));
}
