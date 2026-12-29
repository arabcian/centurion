#include "operationevents.h"
#include "tablefit.h"
#include "consolelog.h"
#include "unlock.h"
#include "cosearchdialog.h"
#include "cofirstfailure.h"
#include "coarchive.h"
#include "cpustressbox.h"
#include "corecovery.h"
#include "profilediff.h"
#include "cohistory.h"
#include "pageparts.h"
#include "glyphs.h"
#include <QTabWidget>
#include <QBrush>
#include <set>
#include <QUuid>
#include "coinsights.h"
#include "notify.h"
#include "curvepage.h"
#include "hometab.h"
#include "mainwindow.h"
#include "privileged.h"
#include "platformprofile.h"
#include "ryzentab.h"
#include "scenes.h"
#include "theme.h"
#include <QCloseEvent>
#include <QCoreApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFileDialog>
#include <QCryptographicHash>
#include "sysinfo.h"
#include <QFile>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QMap>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QProgressBar>
#include <QSplitter>
#include <QSettings>
#include <QStandardPaths>
#include <QSaveFile>
#include <QXmlStreamWriter>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>
#include <memory>
#include <algorithm>
#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>

using namespace cosearch;

static QString stateDir() {
    return (qEnvironmentVariableIsEmpty("XDG_STATE_HOME") ? QDir::homePath() + "/.local/state"
                                                           : qEnvironmentVariable("XDG_STATE_HOME")) + "/centurion";
}
/// Written before every trial, removed when the search ends: still there at the next start = it was interrupted.
static QString journalPath() { return stateDir() + "/co-search-session.json"; }
static QString crashGuardPath() { return stateDir() + "/co-search-crash-guards.json"; }
static QString allCoreGuardPath() { return stateDir() + "/co-search-allcore-guard.json"; }
static QString settingsPath() { return QFileInfo(scenes::dir()).path() + "/co-search.json"; }
/// BIOS version the firmware reports; CO behaviour changes with the AGESA a BIOS update brings.
static QString biosVersion() {
    QFile f(QStringLiteral("/sys/class/dmi/id/bios_version"));
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.read(128)).trimmed() : QString();
}
/// Rated top clock of a CPU in MHz (cpufreq cpuinfo_max_freq; amd-pstate: its highest-performance clock), 0 = unknown.
static int ratedMhz(int cpu) {
    QFile f(QStringLiteral("/sys/devices/system/cpu/cpu%1/cpufreq/cpuinfo_max_freq").arg(cpu));
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.read(32)).trimmed().toInt() / 1000 : 0;
}
static QString readBootId() {
    QFile boot(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    return boot.open(QIODevice::ReadOnly) ? QString::fromUtf8(boot.readAll()).trimmed() : QString();
}

// The in-flight trial is written AFTER Search::next(), not reconstructed from a pre-trial
// snapshot. The signature allows rejecting corrupt/stale journals before applying any CO.
static QString decisionText(const Trial &t) {
    auto tr=[](const char *s){return QCoreApplication::translate("CoSearchDialog",s);};
    QString reason;
    switch(t.reason) {
    case DecisionReason::InitialProbe: reason=tr("Initial probe (limited by safety bounds)"); break;
    case DecisionReason::CoarseDescent: reason=tr("Coarse all-core descent"); break;
    case DecisionReason::FineDescent: reason=tr("Fine all-core descent"); break;
    case DecisionReason::StepDescent: reason=tr("Per-core step descent"); break;
    case DecisionReason::FailedStartRecovery: reason=tr("Failed start: moving towards stock"); break;
    case DecisionReason::FinalVerification: reason=tr("Whole-curve verification"); break;
    case DecisionReason::Replay: reason=tr("Replay of recorded interrupted candidate"); break;
    default: reason=tr("Decision reason unavailable"); break;
    }
    if(t.previousPass) reason+=QStringLiteral(" · ")+tr("Recorded search value: %1").arg(*t.previousPass);
    if(t.failureBoundary) reason+=QStringLiteral(" · ")+tr("Excluded failure boundary: %1 and below").arg(*t.failureBoundary);
    return reason;
}

static QJsonObject trialSignature(const Trial &t) {
    QJsonArray per;
    for (int x : t.perCore) per << x;
    return QJsonObject{{"what", t.what},
                       {"all", t.allCore ? QJsonValue(*t.allCore) : QJsonValue(QJsonValue::Null)},
                       {"per", per}, {"seconds", t.seconds()}};
}

// Reconstruct scope from the real selected trial, not from its display text.
static QJsonObject selectedEvidence(const Search &search, const Trial &trial, const QString &boot) {
    const bool isolated = search.perCoreSearching() && !trial.allCore;
    QJsonObject o{{"event_boot", boot}, {"scope", isolated ? "isolated" : search.confirming() ? "verification" : "all-core"},
                  {"decision", int(trial.reason)}, {"planned_seconds", trial.seconds()}};
    if (trial.previousPass) o["previous_pass"] = *trial.previousPass;
    if (trial.failureBoundary) o["failure_boundary"] = *trial.failureBoundary;
    if (trial.allCore) o["all_offset"] = *trial.allCore;
    if (isolated && trial.perCore.size() == search.cores().size()) {
        int index = -1;
        for (int i = 0; i < trial.perCore.size(); ++i) if (trial.perCore[i] != 0) {
            if (index >= 0) { index = -1; break; }
            index = i;
        }
        if (index >= 0) {
            const auto &c = search.cores().at(index);
            o["core"] = index; o["ccd"] = c.ccd; o["slot"] = c.slot; o["value"] = trial.perCore.at(index);
        } else o["scope"] = QStringLiteral("unknown");
    } else if (!trial.allCore) {
        QJsonArray offsets; for (int x : trial.perCore) offsets << x;
        o["curve_offsets"] = offsets;
    }
    return o;
}

static QString observedLabel(const QJsonObject &o) {
    auto tr=[](const char *s){return QCoreApplication::translate("CoSearchDialog",s);};
    switch (cohistory::outcome(o)) {
    case cohistory::Result::Passed: return tr("Passed observed tests");
    case cohistory::Result::Failed: return tr("Observed failure");
    case cohistory::Result::Interrupted: return tr("Interrupted / recovery failure");
    default: return tr("Unknown / legacy evidence");
    }
}

// Frozen archive and active-session snapshots use the same view. No helper, journal or live-state mutation.
static void showEvidence(QWidget *parent, const QJsonObject &record) {
    auto tr=[](const char *s){return QCoreApplication::translate("CoSearchDialog",s);};
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("ccdEvidenceTimeline")); dlg.setWindowTitle(tr("CCD Evidence and Decision Timeline")); dlg.resize(1050, 660);
    auto *layout = new QVBoxLayout(&dlg);
    auto *hint = new QLabel(tr("Only identified isolated probes count towards the heatmap. P = pass, F = failure, I = interruption. Blank means no eligible observation, not stock stability. Different boot conditions can affect results."));
    hint->setWordWrap(true); layout->addWidget(hint);
    auto *tabs = new QTabWidget; layout->addWidget(tabs, 1);
    auto *heat = new QWidget; auto *hv = new QVBoxLayout(heat);
    const auto summary = cohistory::summarizeRecord(record);
    auto *quality = new QLabel(tr("%1 isolated candidate cells; %2 other, invalid or legacy records excluded from counts.")
        .arg(qulonglong(summary.cells.size())).arg(qulonglong(summary.rejected)));
    quality->setWordWrap(true); hv->addWidget(quality);
    auto *map = new QTableWidget; map->setEditTriggers(QAbstractItemView::NoEditTriggers); hv->addWidget(map,1);
    std::set<int> offsets;
    for (const auto &[key, counts] : summary.cells) { Q_UNUSED(counts); offsets.insert(std::get<2>(key)); }
    QStringList headers{tr("Physical core"),tr("Recorded CO"),tr("Walk state")};
    QMap<int,int> columns;
    for (int offset : offsets) { columns.insert(offset, int(headers.size())); headers << QString::number(offset); }
    map->setColumnCount(headers.size()); map->setHorizontalHeaderLabels(headers);
    const auto topology = record.value("topology").toArray();
    map->setRowCount(int(std::min<qsizetype>(topology.size(),512)));
    for (int row=0;row<map->rowCount();++row) {
        const auto c=topology.at(row).toObject(); const int ccd=c.value("ccd").toInt(-1), slot=c.value("slot").toInt(-1);
        const bool excluded=c.value("excluded").toBool();
        auto cell=[&](int col,const QString &text){ auto *item=new QTableWidgetItem(text); map->setItem(row,col,item); return item; };
        cell(0,ccd<0||slot<0 ? tr("Unknown") : QStringLiteral("CCD %1 / %2").arg(ccd).arg(slot));
        cell(1,c.value("value").isDouble()?QString::number(c.value("value").toInt()):tr("Unknown"));
        cell(2,excluded?tr("Excluded"):c.value("walk_done").isBool()?(c.value("walk_done").toBool()?tr("Walk completed"):tr("Incomplete")):tr("Unknown"));
        for (int offset : offsets) {
            const auto it=summary.cells.find({ccd,slot,offset}); if (it==summary.cells.end()) continue;
            const auto &n=it->second;
            auto *item=cell(columns.value(offset),QStringLiteral("P:%1 F:%2 I:%3").arg(qulonglong(n.passed)).arg(qulonglong(n.failed)).arg(qulonglong(n.interrupted)));
            const auto state=n.contradictory()?tr("Conflicting observations"):n.failed?tr("Observed failure"):n.interrupted?tr("Interrupted / recovery failure"):tr("Passed observed tests");
            item->setToolTip(state); item->setData(Qt::UserRole, n.contradictory()?3:n.failed?2:n.interrupted?1:0);
            // Text carries the full status even if color is unavailable.
        }
    }
    theme::bindPresentation(map,[map]{
        for(int r=0;r<map->rowCount();++r) for(int c=3;c<map->columnCount();++c) if(auto *i=map->item(r,c)) {
            const int state=i->data(Qt::UserRole).toInt();
            i->setForeground(QBrush(QColor(state==0?theme::OK:state==2?theme::DANGER:theme::WARN)));
        }
    });
    TableFit::apply(map);
    tabs->addTab(heat,tr("Isolated probe heatmap"));
    auto *timeline=new QWidget; auto *tv=new QVBoxLayout(timeline);
    auto *filter=new QLineEdit; filter->setPlaceholderText(tr("Filter event ID, boot, core, decision or result…")); filter->setClearButtonEnabled(true); tv->addWidget(filter);
    auto *events=new QTableWidget; events->setColumnCount(7); events->setHorizontalHeaderLabels({tr("Selected time"),tr("Boot"),tr("Event ID"),tr("Scope"),tr("Candidate"),tr("Decision"),tr("Result")});
    events->setSelectionBehavior(QAbstractItemView::SelectRows); events->setSelectionMode(QAbstractItemView::SingleSelection); events->setEditTriggers(QAbstractItemView::NoEditTriggers); tv->addWidget(events,2);
    auto *detail=new QPlainTextEdit; detail->setReadOnly(true); tv->addWidget(detail,1);
    auto attempts=record.value("attempts").toArray();
    if(record.value("unresolved_event").isObject()) attempts.append(record.value("unresolved_event"));
    constexpr int maxRows=4096;
    const auto first=std::max<qsizetype>(0,attempts.size()-maxRows);
    if(first) { auto *n=new QLabel(tr("Showing newest %1 events; %2 earlier events not displayed.").arg(maxRows).arg(first)); tv->insertWidget(0,n); }
    events->setRowCount(int(attempts.size()-first));
    for(int row=0;row<events->rowCount();++row) {
        const auto a=attempts.at(first+row).toObject();
        const auto stamp=a.value("selected_ms").toInteger();
        const auto time=stamp>0?QDateTime::fromMSecsSinceEpoch(stamp).toLocalTime().toString(Qt::ISODateWithMs):a.value("t").toInteger()>0?QDateTime::fromSecsSinceEpoch(a.value("t").toInteger()).toLocalTime().toString(Qt::ISODate):tr("Unknown");
        Trial t; const int decision=a.value("decision").toInt(-1);
        if(decision>=int(DecisionReason::Unknown)&&decision<=int(DecisionReason::Replay)) t.reason=DecisionReason(decision);
        if(a.value("previous_pass").isDouble())t.previousPass=a.value("previous_pass").toInt();
        if(a.value("failure_boundary").isDouble())t.failureBoundary=a.value("failure_boundary").toInt();
        QString scope=a.value("scope").toString();
        if(scope==QStringLiteral("isolated")) scope=QStringLiteral("CCD %1 / %2").arg(a.value("ccd").toInt(-1)).arg(a.value("slot").toInt(-1));
        else if(scope==QStringLiteral("verification"))scope=tr("Whole-curve verification");
        else if(scope==QStringLiteral("all-core"))scope=tr("All-core");
        else scope=tr("Unknown");
        const QStringList cells{time,a.value("event_boot").toString(tr("Unknown")),cohistory::eventId(a).isEmpty()?tr("Unknown"):cohistory::eventId(a),scope,a.value("what").toString(),decisionText(t),observedLabel(a)};
        for(int c=0;c<cells.size();++c){auto *i=new QTableWidgetItem(cells[c]);i->setToolTip(cells[c]);events->setItem(row,c,i);}
    }
    events->horizontalHeader()->setStretchLastSection(true);
    QObject::connect(events,&QTableWidget::currentCellChanged,&dlg,[=](int row,int,int,int){
        detail->setPlainText(row>=0?profilediff::display(attempts.at(first+row)):QString());
    });
    QObject::connect(filter,&QLineEdit::textChanged,&dlg,[=](const QString &q){
        for(int r=0;r<events->rowCount();++r){bool match=q.trimmed().isEmpty();for(int c=0;c<events->columnCount();++c)match|=events->item(r,c)->text().contains(q.trimmed(),Qt::CaseInsensitive);events->setRowHidden(r,!match);}
        if(events->currentRow()>=0&&events->isRowHidden(events->currentRow())){events->setCurrentItem(nullptr);detail->clear();}
    });
    if(events->rowCount()) events->selectRow(events->rowCount()-1);
    tabs->addTab(timeline,tr("Decision timeline"));
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons); QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); dlg.exec();
}

static std::optional<QJsonArray> readCrashGuards() {
    return corecovery::readCrashGuards(crashGuardPath());
}

static std::optional<QJsonObject> readAllCoreGuard() {
    return corecovery::readAllCoreGuard(allCoreGuardPath());
}

// Retain failed candidates across NEW searches too, so "start again" cannot silently
// rediscover the same destructive offset. A record is specific to the physical topology.
static bool saveCrashGuard(const Search &s, const Trial &t) {
    if (t.allCore.has_value()) {
        // One offset on every core (descent or confirmation): guarded for all-core searches. The least negative
        // crash is kept. A per-core probe tests one core alone and is not limited by it.
        const auto old = readAllCoreGuard();
        if (!old) return false;
        const int failed = old->isEmpty() ? *t.allCore : std::max(*t.allCore, old->value("failed").toInt());
        if (failed >= 0) return true;
        QDir().mkpath(stateDir());
        QSaveFile f(allCoreGuardPath());
        const QByteArray data = QJsonDocument(QJsonObject{{"version", 1}, {"failed", failed}, {"bios", biosVersion()}}).toJson();
        return f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.commit();
    }
    if (t.perCore.size() != s.cores().size()) return true;
    int suspect = -1;
    for (int i = 0; i < t.perCore.size(); ++i) {
        if (t.perCore[i] >= 0) continue;
        if (suspect >= 0) return true;  // combined confirmation: no unambiguous culprit
        suspect = i;
    }
    if (suspect < 0) return true;
    const Core &c = s.cores()[suspect];
    const auto old = readCrashGuards();
    if (!old) return false;
    QJsonArray logical;
    for (int cpu : c.cpus) logical << cpu;
    QJsonArray fresh;
    int mostConservative = t.perCore[suspect];
    for (const QJsonValue &v : *old) {
        const QJsonObject item = v.toObject();
        if (item.value("ccd").toInt(-1) == c.ccd && item.value("slot").toInt(-1) == c.slot) {
            mostConservative = std::max(mostConservative, item.value("failed").toInt(-50));
        } else fresh << item;
    }
    fresh << QJsonObject{{"ccd", c.ccd}, {"slot", c.slot}, {"cpus", logical},
                         {"failed", mostConservative}, {"bios", biosVersion()}};
    return corecovery::saveGuards(crashGuardPath(), fresh);
}

/// Recorded crash guards by coreKey(); empty when there are none or the file is unreadable.
static int coreKey(int ccd, int slot) { return ccd * 1000 + slot; }
static constexpr int DEFAULT_START = -15;  // per-core Start of a core with no typed / preset value
static QHash<int, int> crashGuardMap(const QJsonArray &guards) {
    QHash<int, int> out;
    for (const QJsonValue &v : guards) {
        const QJsonObject o = v.toObject();
        const int key = coreKey(o.value("ccd").toInt(), o.value("slot").toInt());
        out.insert(key, std::max(out.value(key, -50), o.value("failed").toInt()));
    }
    return out;
}

/// Physical cores that can be searched (parked CCDs left out), in CCD / slot order.
static QList<Core> coresOf(const ryzen::Layout &layout) {
    QList<Core> cores;
    for (auto it = layout.cores.cbegin(); it != layout.cores.cend(); ++it) {
        if (layout.parked.contains(it.key())) continue;
        for (int i = 0; i < it.value().size(); ++i)
            cores << Core{it.key(), i, it.value()[i].cpus, it.value()[i].highestPerf.value_or(-1)};
    }
    return cores;
}

static bool applyCrashGuards(Search &s) {
    const auto guards = readCrashGuards();
    const auto all = readAllCoreGuard();
    if (!guards || !all) return false;
    if (!all->isEmpty()) s.guardAllCore(all->value("failed").toInt());
    for (const QJsonValue &v : *guards) {
        const QJsonObject o = v.toObject();
        QList<int> cpus;
        for (const QJsonValue &cpu : o.value("cpus").toArray()) cpus << cpu.toInt(-1);
        s.guardAgainstCrash(o.value("ccd").toInt(-1), o.value("slot").toInt(-1), cpus,
                            o.value("failed").toInt(0));
    }
    return true;
}

/// One coloured log line; `stamp` empty = indented continuation line (no time).
static void logLine(QPlainTextEdit *log, const QString &stamp, const QString &text, const char *color) {
    log->appendHtml(QStringLiteral("<span style=\"color:%1;\">%2</span><span style=\"color:%3; white-space:pre;\">%4</span>")
        .arg(theme::MUTED, stamp.isEmpty() ? QStringLiteral("          ") : stamp + QStringLiteral("  "), color,
             text.toHtmlEscaped().replace('\n', "<br>")));
}

static QString statusSheet(const char *tone) {
    return theme::banner(tone ? tone : theme::MUTED, "#coStatus") + QStringLiteral(" #coStatus { padding: 5px 10px; }");
}

// Preserve semantic roles rather than the old RGB values when changing theme.
// Only the displayed item brushes change; no search/table reconstruction or
// topology detection is triggered by the theme signal.
namespace {
constexpr int CoreForegroundRole = Qt::UserRole + 40;
constexpr int CoreTestingRole = Qt::UserRole + 41;
static const char *coreTone(int id) {
    const char *const tokens[]{nullptr,theme::MUTED,theme::FG_DIM,theme::ACCENT,theme::PURPLE,theme::OK,theme::WARN,theme::INFO,theme::DANGER};
    return id>=1 && id<9 ? tokens[id] : nullptr;
}
static void setCoreTone(QTableWidgetItem *item, const char *tone) {
    for(int id=1;id<9;++id) if(coreTone(id)==tone) {
        item->setData(CoreForegroundRole,id); item->setForeground(QColor(tone)); return;
    }
}
static QColor coreTestingWash() { QColor c(theme::ACCENT); c.setAlphaF(0.14); return c; }
static void refreshCoreColors(QTableWidget *table) {
    const QSignalBlocker blocker(table);
    for(int row=0;row<table->rowCount();++row) for(int col=0;col<table->columnCount();++col) {
        auto *item=table->item(row,col); if(!item) continue;
        if(const auto *tone=coreTone(item->data(CoreForegroundRole).toInt())) item->setForeground(QColor(tone));
        if(item->data(CoreTestingRole).toBool()) item->setBackground(coreTestingWash());
    }
}
}


CoSearchDialog::CoSearchDialog(QWidget *parent) : QDialog(parent), notifier_(new Notifier(this)) {
    connect(&operations::events(), &operations::Events::helperChanged, this, [this] {
        if (!pendingStockReset_) return;
        const auto reason = std::exchange(pendingStockReset_, std::nullopt);
        requestStockReset(*reason);
    }, Qt::QueuedConnection);
    connect(this, &QObject::destroyed, &operations::events(), operations::notifyChanged, Qt::QueuedConnection);
    setWindowTitle(tr("Ryzen CO Search Assistant (Experimental)"));
    // Start with the compact layout before remembering any subsequent resizes.
    setObjectName(QStringLiteral("coSearchAssistant"));
    resize(900, 560);
    const auto syncLock = [this](bool unlocked) {
        if (!unlocked && operationActive()) cancel();
        setEnabled(unlocked || cpuLease_);
    };
    connect(&unlock::Manager::instance(), &unlock::Manager::changed, this, syncLock);
    connect(&operations::events(), &operations::Events::changed, this,
            [this] { setEnabled(unlock::Manager::instance().unlocked() || cpuLease_); });
    syncLock(unlock::Manager::instance().unlocked());
    auto *v = new QVBoxLayout(this);
    auto *form = new QFormLayout;
    auto *row1 = new QHBoxLayout;
    mode_ = new QComboBox;
    mode_->addItem(tr("All-core"), int(Mode::AllCore));
    mode_->addItem(tr("Per-core"), int(Mode::PerCore));
    mode_->setCurrentIndex(mode_->findData(int(Mode::PerCore)));  // new installs prefer direct isolated searches
    level_ = new QComboBox;
    level_->addItem(tr("Fast"), name(Level::Fast));
    level_->addItem(tr("Medium"), name(Level::Medium));
    level_->addItem(tr("Long"), name(Level::Long));
    level_->setToolTip(tr("Per-core: 24-second probes (12 s steady + all 10 boost/idle patterns), then the "
                          "verification of the whole set at every level: 30 minutes, or the test preset chosen under Verification.\n"
                          "Fast: 1 probe cycle. Medium: 2 probe cycles. Long: 3 probe cycles.\n"
                          "All-core trials use full 60-second cycles; its confirmation is 1 / 2 / 3 cycles per core "
                          "and 1 / 2 / 5 all-core cycles, or the test preset."));
    limit_ = new QSpinBox;
    limit_->setRange(ryzen::coFloor(), -5);
    limit_->setValue(-30);
    limit_->setToolTip(tr("Most negative offset to try. The CPU's own allowed range (ryzen-co-helper) still applies."));
    row1->addWidget(mode_);
    row1->addWidget(new QLabel(tr("Level:")));
    row1->addWidget(level_);
    row1->addWidget(new QLabel(tr("Limit:")));
    row1->addWidget(limit_);
    allStart_ = new QSpinBox;
    allStart_->setRange(ryzen::coFloor(), -1);
    allStart_->setValue(-5);
    allStart_->setToolTip(tr("All-core starts here. Enable Refine by 1 to choose the initial step. "
                             "Per-core uses each core's own Start in the table instead."));
    row1->addWidget(new QLabel(tr("All-core start:")));
    row1->addWidget(allStart_);
    row1->addStretch();
    auto *readme = new QPushButton(QStringLiteral("README"));
    readme->setAutoDefault(false);
    readme->setToolTip(tr("Read how CO Search works"));
    connect(readme, &QPushButton::clicked, this, [this] {
        if (auto *existing = findChild<QDialog *>(QStringLiteral("coSearchReadme"), Qt::FindDirectChildrenOnly)) {
            existing->showNormal();
            existing->raise();
            existing->activateWindow();
            return;
        }
        auto *dialog = new QDialog(this);
        dialog->setObjectName(QStringLiteral("coSearchReadme"));
        dialog->setWindowTitle(tr("CO Search README"));
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->resize(620, 380);
        auto *layout = new QVBoxLayout(dialog);
        auto *text = new QTextBrowser;
        text->setPlainText(tr(
            "Finds negative Curve Optimizer offsets with FFT / integer workload and boost/idle transitions. "
            "All-core runs 60-second cycles (40 s steady + 20 s transitions) to find one "
            "offset for every core, from its Start. Per-core tests one core at a time (the others at stock) from that "
            "core's Start (typed in the table, or taken from a saved preset), going more negative by your step; the "
            "first failure ends that core and keeps its last passing value, and nothing as negative as the failed "
            "value is tried on it again. If a core's Start fails, it climbs back towards stock by the step. A value "
            "that crashed the machine is never tried on that core again, in any later search either. Untick a core to "
            "leave it at stock. The final per-core set is then verified for 30 minutes with the whole curve applied, "
            "single-core loads alternating with all-core loads up to the power limit, and one thread hopping from core to core. "
            "Your own set of tests, as long as you like, can take the place of those 30 minutes: put it together under "
            "Health → Curve Stability → CO Search Presets and choose it under Verification. "
            "The curve is reset to stock when the search ends; the result is saved as a Ryzen Curve profile, not applied. "
            "Passing is NOT proof of long-term stability. A hard freeze may still require rebooting: the search can resume after it."));
        layout->addWidget(text, 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        layout->addWidget(buttons);
        dialog->show();
    });
    row1->addWidget(readme);
    form->addRow(tr("Search:"), row1);
    auto *tuningRow = new QHBoxLayout;
    preset_ = new QComboBox;
    preset_->setToolTip(tr("Fill every core's Start from a saved Ryzen Curve profile (per-core values; an all-core value "
                           "for cores without one; disabled slots are unticked). You can still edit single cores."));
    step_ = new QSpinBox;
    step_->setRange(1, 10);
    step_->setValue(1);
    step_->setToolTip(tr("CO points to go more negative after each passing probe (and back towards stock after a failed "
                         "Start). Default 1: the result is the exact last passing value. A larger step is faster, but "
                         "the result can be up to step - 1 points more conservative than the core could hold."));
    applyTuning_ = new QPushButton(tr("Apply to next trials"));
    applyTuning_->setToolTip(tr("You can change the step during an active per-core search. It affects only future candidates, never the test already running or stored reboot exclusions."));
    applyTuning_->setEnabled(false);
    tuningRow->addWidget(new QLabel(tr("Preset:")));
    tuningRow->addWidget(preset_, 1);
    tuningRow->addWidget(new QLabel(tr("Step:")));
    tuningRow->addWidget(step_);
    refine_ = new QCheckBox(tr("Refine by 1"));
    refine_->setToolTip(tr("All-core uses the selected step until a failure, then probes individual points inside the safe bracket. Off keeps the original five-point walk."));
    continuous_ = new QCheckBox(tr("Repeat confirmation until unchecked (500 ms between loads)"));
    continuous_->setToolTip(tr("Choose before starting: it needs a stock measurement first. Uncheck to finish after the current round. Stop cancels and resets the curve."));
    tuningRow->addWidget(refine_);
    tuningRow->addWidget(applyTuning_);
    tuningRow->addStretch();
    form->addRow(tr("Search controls:"), tuningRow);
    form->addRow(tr("Stability:"), continuous_);
    auto *ownRow = new QHBoxLayout;
    ownCommand_ = new QLineEdit;
    ownCommand_->setMaxLength(1024);
    ownCommand_->setPlaceholderText(tr("Optional: your own stress command, for example mprime -t"));
    ownCommand_->setToolTip(tr("Runs as you, never as root, at the end of every verification round with the whole curve applied. It passes when it\n"
                               "is still running after this time (Centurion then ends it) or exits with code 0. Another exit code, a crash\n"
                               "or a Prime95 error message is a failure: every undervolted core backs off by 1. No shell is used; for shell\n"
                               "syntax or a working folder write sh -c \"cd ~/folder && ./program\"."));
    ownMinutes_ = new QSpinBox;
    ownMinutes_->setRange(1, 240);
    ownMinutes_->setValue(10);
    ownMinutes_->setSuffix(tr(" min"));
    testPreset_ = new QComboBox;
    testPreset_->setAccessibleName(tr("Verification tests"));
    form->addRow(tr("Verification tests:"), testPreset_);
    ownRow->addWidget(ownCommand_, 1);
    ownRow->addWidget(ownMinutes_);
    form->addRow(tr("Own test:"), ownRow);
    auto *row2 = new QHBoxLayout;
    scene_ = new QComboBox;
    scene_->setToolTip(tr("Scene applied for the search: set it to the power level you will use every day, since the\n"
                          "offsets a CPU holds depend on the clocks and temperatures that level gives. The read-only scene\n"
                          "CO Verification is always there: Performance and the \"CO validation\" preset. Greyed-out scenes\n"
                          "cannot be used for a search; their tooltip says why. The previous scene is applied again afterwards."));
    row2->addWidget(scene_, 1);
    form->addRow(tr("CO search scene:"), row2);
    v->addLayout(form);
    estimate_ = new QLabel;
    estimate_->setProperty("role", "muted");
    estimate_->setWordWrap(true);
    v->addWidget(estimate_);
    coreProgress_ = new QProgressBar(this);
    coreProgress_->setAccessibleName(tr("Completed search cores"));
    coreProgress_->setFormat(tr("Core search: %v / %m"));
    coreProgress_->hide();
    v->addWidget(coreProgress_);

    auto *row = new QHBoxLayout;
    row->addStretch();
    saveResult_ = new QPushButton(tr("Save result as profile…"));
    saveResult_->setToolTip(tr("Save the table's Result column as a named Ryzen Curve profile. It is listed under Ryzen Curve "
                               "and in Preset here. A search that did not finish its verification is saved as not verified."));
    loadResult_ = new QPushButton(tr("Use result as Start"));
    loadResult_->setToolTip(tr("Copy the Result column into the Start column (per-core), to continue from it in the next search."));
    verifyBtn_ = new QPushButton(tr("Verify a profile…"));
    verifyBtn_->setToolTip(tr("Run only the verification (the test preset chosen under Verification, or the built-in tests) on a saved "
                              "Ryzen Curve profile, without searching: after a BIOS update, or when the weather got warmer. "
                              "A failing core backs off as in a search; the result is saved as a new profile."));
    guardsBtn_ = new QPushButton(tr("Crash guards…"));
    guardsBtn_->setToolTip(tr("Values that crashed this machine are never tested again on that core. List them, with the BIOS "
                              "they were recorded under, and remove ones you no longer trust (e.g. after a BIOS update)."));
    go_ = new QPushButton(tr("Start search"));
    go_->setObjectName("btnAccent");
    stop_ = new QPushButton(tr("Stop and reset"));
    stop_->setObjectName("btnDanger");
    stop_->setEnabled(false);
    resume_ = new QPushButton(tr("Resume benchmark"));
    resume_->hide();
    connect(resume_, &QPushButton::clicked, this, &CoSearchDialog::resumeMeasurement);
    auto *mapToggle = new QPushButton(tr("CCD overview"));
    mapToggle->setCheckable(true);
    auto *mapHost = new QWidget;
    coreMap_ = new QGridLayout(mapHost);
    coreMap_->setContentsMargins(0, 0, 0, 0);
    mapHost->hide();
    connect(mapToggle, &QPushButton::toggled, mapHost, &QWidget::setVisible);
    auto *history = new QPushButton(tr("Trial history…"));
    connect(history, &QPushButton::clicked, this, &CoSearchDialog::showAttemptHistory);
    row->addWidget(mapToggle);
    row->addWidget(history);
    auto *archive = new QPushButton(tr("Session archive…"));
    connect(archive, &QPushButton::clicked, this, &CoSearchDialog::showSessionArchive);
    row->addWidget(archive);
    row->addWidget(guardsBtn_);
    row->addWidget(verifyBtn_);
    row->addSpacing(12);
    row->addWidget(saveResult_);
    row->addWidget(loadResult_);
    v->addLayout(row);
    auto *actions = new QHBoxLayout;
    actions->addStretch();
    actions->addWidget(go_);
    actions->addWidget(resume_);
    actions->addWidget(stop_);
    v->addLayout(actions);
    status_ = new QLabel(tr("Not started. The current CPU curve must be stock."));
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    status_->setObjectName("coStatus");
    theme::setLiveSheet(status_, [] { return statusSheet(nullptr); });
    v->addWidget(status_);
    v->addWidget(mapHost);
    table_ = new QTableWidget(0, 5);
    theme::bindPresentation(table_, [table=table_] { refreshCoreColors(table); });
    table_->setHorizontalHeaderLabels({tr("Core"), tr("Start"), tr("Result"), tr("Status"), tr("Notes")});
    table_->setToolTip(tr("Per-core: Start is the core's first probe (0 = one step below stock). Untick a core to leave "
                          "it at stock (0) for the whole search and in the saved result."));
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->verticalHeader()->hide();
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setAccessibleName(tr("CO search activity log"));
    auto *split = new QSplitter(Qt::Horizontal, this);
    split->addWidget(table_);
    split->addWidget(log_);
    split->setChildrenCollapsible(false);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    const QString splitterKey = QStringLiteral("ui/co_search_splitter");
    QSettings prefs(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui"));
    split->restoreState(prefs.value(splitterKey).toByteArray());
    connect(split, &QSplitter::splitterMoved, split, [split, splitterKey] {
        QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui")).setValue(splitterKey, split->saveState());
    });
    v->addWidget(split, 1);
    if (theme::experimentalEnabled()) {
        // Three equal cards of settings, the state, the cores beside the log, and the bar with the one primary action.
        using namespace pageparts;
        resize(1240, 800);
        v->setContentsMargins(theme::GAP_L, theme::GAP_M, theme::GAP_L, theme::GAP_M);
        v->setSpacing(theme::GAP_S);
        const auto card = [](const QString &title, const char *glyph, const QList<std::pair<QString, QWidget *>> &fields) {
            auto *box = new QGroupBox(title);
            glyphs::title(box, glyph);
            auto *grid = new QGridLayout(box);
            grid->setContentsMargins(theme::GAP_L, theme::GAP_S, theme::GAP_L, theme::GAP_M);
            grid->setHorizontalSpacing(theme::GAP_M);
            grid->setVerticalSpacing(theme::GAP_S);
            grid->setColumnStretch(1, 1);
            int line = 0;
            for (const auto &[name, field] : fields) {
                if (name.isEmpty()) grid->addWidget(field, line, 0, 1, 2);
                else {
                    auto *label = new QLabel(QString(name).remove(QLatin1Char(':')));
                    label->setBuddy(field);
                    grid->addWidget(label, line, 0);
                    grid->addWidget(field, line, 1);
                }
                grid->setRowMinimumHeight(line, HEAD_ROW - 4);
                ++line;
            }
            grid->setRowStretch(line, 1);
            return box;
        };
        auto *step = new QWidget;
        auto *stepRow = new QHBoxLayout(step);
        stepRow->setContentsMargins(0, 0, 0, 0);
        stepRow->addWidget(step_, 1);
        stepRow->addWidget(refine_);
        ownCommand_->setAccessibleName(tr("Own test:"));
        table_->setShowGrid(false);
        table_->setAlternatingRowColors(true);
        log_->setPlaceholderText(tr("What the search does is listed here."));
        for (QComboBox *choice : {preset_, scene_, testPreset_}) {
            choice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            choice->setMinimumContentsLength(12);
        }
        // The label's own words go into the tooltip; the row has room for the short form.
        continuous_->setAccessibleName(continuous_->text());
        continuous_->setToolTip(continuous_->text() + QLatin1Char('\n') + continuous_->toolTip());
        continuous_->setText(tr("Repeat confirmation until unchecked"));
        auto *cards = new Triptych(
            card(tr("Search"), "lens", {{tr("Mode"), mode_}, {tr("Level:"), level_}, {tr("Limit:"), limit_}, {tr("All-core start:"), allStart_}}),
            card(tr("Search Controls"), "sliders", {{tr("Preset:"), preset_}, {tr("Step:"), step}, {tr("Verification:"), testPreset_}, {QString(), applyTuning_}}),
            card(tr("Conditions"), "load", {{tr("CO search scene:"), scene_}, {tr("Own test:"), ownMinutes_}, {QString(), ownCommand_}, {QString(), continuous_}}));
        glyphs::button(go_, "play");
        glyphs::button(resume_, "play");
        glyphs::button(stop_, "stop");
        glyphs::button(saveResult_, "save");
        glyphs::button(loadResult_, "copy");
        glyphs::button(verifyBtn_, "shield");
        glyphs::button(guardsBtn_, "missing");
        glyphs::button(history, "history");
        glyphs::button(archive, "archive");
        glyphs::button(mapToggle, "cores");
        glyphs::button(readme, "note");
        centred({status_, estimate_});
        for (QLayout *old : std::initializer_list<QLayout *>{form, row, actions}) old->setEnabled(false);
        const auto labels = findChildren<QLabel *>(QString(), Qt::FindDirectChildrenOnly);
        for (QLabel *label : labels) if (label != status_ && label != estimate_) label->hide();  // the form's; the cards name the fields
        for (QLayout *old : std::initializer_list<QLayout *>{form, row, actions}) delete old;
        v->insertWidget(0, cards);
        v->insertWidget(1, status_);
        v->insertWidget(2, coreProgress_);
        v->insertWidget(3, (new ActionBar(strip({mapToggle, history, archive}), nullptr, strip({guardsBtn_, readme})))->bare(HEAD_ROW));
        v->addWidget(estimate_);
        v->addWidget(new ActionBar(strip({stop_, resume_}), new Keys(verifyBtn_, primary(go_), loadResult_), saveResult_));
        split->setHandleWidth(theme::GAP_M);
    }

    loadSettings();
    connect(refine_, &QCheckBox::toggled, this, &CoSearchDialog::updateEstimate);
    connect(continuous_, &QCheckBox::toggled, this, &CoSearchDialog::updateEstimate);
    connect(ownCommand_, &QLineEdit::textChanged, this, &CoSearchDialog::updateEstimate);
    connect(ownMinutes_, &QSpinBox::valueChanged, this, &CoSearchDialog::updateEstimate);
    connect(&cotest::events(), &cotest::Events::changed, this, &CoSearchDialog::reloadTestPresets);
    for (QComboBox *c : {mode_, level_, testPreset_}) connect(c, &QComboBox::currentIndexChanged, this, &CoSearchDialog::updateEstimate);
    for (QSpinBox *spin : {limit_, allStart_, step_})
        connect(spin, &QSpinBox::valueChanged, this, &CoSearchDialog::updateEstimate);
    connect(preset_, &QComboBox::activated, this, [this] {
        if (running_ || finalizing_ || preset_->currentData().toString().isEmpty()) return;
        applyPreset(preset_->currentData().toString());
    });
    connect(mode_, &QComboBox::currentIndexChanged, this, [this] { if (!running_) refreshTable(); });
    connect(applyTuning_, &QPushButton::clicked, this, &CoSearchDialog::applyTuning);
    connect(table_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *it) {
        if (running_ || it->column() != 0 || !(it->flags() & Qt::ItemIsUserCheckable)) return;
        const int key = it->data(Qt::UserRole).toInt();
        if (it->checkState() == Qt::Checked) excluded_.remove(key);
        else excluded_.insert(key);
        saveSettings();
        updateEstimate();
    });
    updateEstimate();
    refreshTable();

    guard_ = new QTimer(this);
    guard_->setInterval(1000);
    connect(guard_, &QTimer::timeout, this, [this] {
        if (running_) updateEstimate();  // elapsed / left
        if (resetting_ || (!running_ && !finalizing_)) return;
        if (running_ && stopIfSuspended()) return;
        updateMeasurementPause();
        if (sceneApplying_ || !running_ || pausedMeasurement_) return;
        if (scenes::gameSessions() > 0 || scenes::activeScene() != startScene_) {
            note(tr("Scene or game tuning ownership changed; cancelling search."), theme::WARN); cancel(); return;
        }
        if (!applying_ && (trial_ || confirmPassed_) && CurvePage::currentCurve("cpu") != expectedCurveRecord_) {
            note(tr("CPU curve was changed externally during this trial; cancelling."), theme::WARN); cancel(); return;
        }
        if (test_ && test_->state() != QProcess::NotRunning
            && sysinfo::presentationClock().count() >= testDeadlineBootMs_) {
            note(tr("CPU test exceeded safety timeout; terminating."), theme::WARN); cancel();
        }
    });
    watch_ = new QTimer(this);
    watch_->setInterval(3000);
    connect(watch_, &QTimer::timeout, this, &CoSearchDialog::watchTick);
    connect(saveResult_, &QPushButton::clicked, this, &CoSearchDialog::saveResultAs);
    connect(loadResult_, &QPushButton::clicked, this, &CoSearchDialog::loadResultIntoStarts);
    updateResultButtons();
    connect(go_, &QPushButton::clicked, this, &CoSearchDialog::start);
    connect(verifyBtn_, &QPushButton::clicked, this, &CoSearchDialog::verifyProfile);
    connect(guardsBtn_, &QPushButton::clicked, this, &CoSearchDialog::manageCrashGuards);
    connect(stop_, &QPushButton::clicked, this, &CoSearchDialog::cancel);
    QTimer::singleShot(0, this, &CoSearchDialog::offerResume);
}

/// Live AMD MCA threshold counters (machinecheckN/<bank>/<block>/error_count, mode 0444): the kernel
/// reads the bank's MISC MSR on every read, so a corrected error shows here at once, while the kernel
/// itself may only log it at the next MCE poll (check_interval, 5 min by default).
static QHash<QString, QString> mceCounters() {
    QHash<QString, QString> out;
    QDirIterator it(QStringLiteral("/sys/devices/system/machinecheck"), {QStringLiteral("error_count")}, QDir::Files,
                    QDirIterator::Subdirectories);
    while (it.hasNext() && out.size() < 4096) {
        const QString p = it.next();
        QFile f(p);
        if (f.open(QIODevice::ReadOnly)) out.insert(p, QString::fromLatin1(f.read(32)).trimmed());
    }
    return out;
}

bool CoSearchDialog::prepareForShutdown() {
    // The event loop stays alive so the current helper can exit and the
    // normal, lease-protected reset can report its result.
    if (!quitting_) {
        quitting_ = true;
        if (operationActive()) cancel();
    }
    return !operationActive();
}

void CoSearchDialog::reject() {
    if (preparing_ || recoveryBusy_ || perfTest_) { cancel(); return; }
    if (running_ || cpuLease_ || finalizing_) { cancel(); return; }
    QDialog::reject();
}

void CoSearchDialog::closeEvent(QCloseEvent *e) {
    if (preparing_ || recoveryBusy_ || perfTest_) { cancel(); e->ignore(); return; }
    if (running_ || cpuLease_ || finalizing_) {
        cancel();
        e->ignore();  // root writes and reset must finish before this controller can be destroyed
    } else QDialog::closeEvent(e);
}

void CoSearchDialog::note(const QString &s, const char *tone) {
    logLine(log_, QDateTime::currentDateTime().toString("HH:mm:ss"), s, tone ? tone : theme::FG_DIM);
    status_->setText(s);
    theme::setLiveSheet(status_, [tone] { return statusSheet(tone); });
}

Tuning CoSearchDialog::tuning() const {
    return {allStart_->value(), step_->value(), refine_->isChecked()};
}

int CoSearchDialog::ownTestMinutes() const {
    return ownTest(ownCommand_->text(), ownMinutes_->value()) ? ownMinutes_->value() : 0;
}

void CoSearchDialog::updateEstimate() {
    const auto mode = Mode(mode_->currentData().toInt());
    const bool perCore = mode == Mode::PerCore;
    refine_->setEnabled((perCore || !running_) && !finalizing_);
    step_->setEnabled((perCore || (!running_ && refine_->isChecked())) && !finalizing_);
    preset_->setEnabled(perCore && !running_ && !finalizing_);
    allStart_->setEnabled(!perCore && !running_ && !finalizing_);
    testPreset_->setEnabled(!running_ && !finalizing_);  // a search keeps the tests it started with
    ownCommand_->setEnabled(!running_ && !finalizing_);  // checked once, at the start
    ownMinutes_->setEnabled(!running_ && !finalizing_);
    // Checked during a search without the stock measurement, it would end the search at its verification.
    continuous_->setEnabled(!running_ || continuous_->isChecked() || !initialStock_.isEmpty());
    // The previous CPU curve may still be applied between finishTrial() and step().
    // Do not replace its pending journal with a non-pending snapshot in that gap.
    applyTuning_->setEnabled(perCore && running_ && !resetting_ && !abort_ && !pausedMeasurement_ &&
                             search_.has_value() && search_->perCoreSearching() && trial_.has_value());
    coreProgress_->setVisible(running_ && search_ && search_->mode() == Mode::PerCore);
    if (running_ && search_) {
        // Core completion is independent of the conditional workload estimate.
        int done = 0, total = 0;
        for (int i = 0; i < search_->cores().size(); ++i) {
            if (search_->mode() == Mode::PerCore && search_->coreState(i).excluded) continue;
            ++total;
            done += search_->mode() == Mode::PerCore ? search_->coreState(i).done : search_->finished();
        }
        coreProgress_->setVisible(perCore && total > 0);
        coreProgress_->setRange(0, std::max(1, total));
        coreProgress_->setValue(done);
        const qint64 elapsed = searchElapsed_.isValid() ? searchElapsed_.elapsed() / 1000 : 0;
        QString progress = tr("Trial %1 · %2 / %3 cores done · %4 h %5 min elapsed")
            .arg(trialNo_).arg(done).arg(total).arg(elapsed / 3600).arg((elapsed / 60) % 60);
        if (cleanTime_.isValid()) {
            const qint64 clean = cleanTime_.elapsed() / 60000;
            progress += QStringLiteral(" · ") + tr("error-free for %1 h %2 min").arg(clean / 60).arg(clean % 60);
        }
        if (pausedMeasurement_) {
            estimate_->setText(progress + QStringLiteral("\n") + tr("Benchmark paused."));
            return;
        }
        if (resetting_ || abort_ || sceneApplying_ || applying_ || !trial_ || !testElapsed_.isValid() ||
            testIndex_ < 0 || testIndex_ >= trial_->tests.size()) {
            estimate_->setText(progress + QStringLiteral("\n") + tr("Remaining time unknown during preparation, result checks, cancellation or restoration."));
            return;
        }
        const qint64 spent = testElapsed_.elapsed() / 1000;
        const qint64 planned = trial_->tests[testIndex_].seconds;
        if (spent >= planned) {
            estimate_->setText(progress + QStringLiteral("\n") + tr("Planned test time elapsed; waiting for the actual result. Remaining time unknown."));
            return;
        }
        qint64 current = planned - spent;
        for (int i = testIndex_+1; i < trial_->tests.size(); ++i) current += trial_->tests[i].seconds;
        auto duration = [](qint64 seconds) { return QStringLiteral("%1:%2:%3").arg(seconds/3600).arg((seconds/60)%60,2,10,QLatin1Char('0')).arg(seconds%60,2,10,QLatin1Char('0')); };
        QString details = tr("Current trial planned load remaining: %1").arg(duration(current));
        const qint64 overhead = measuredTests_ ? measuredOverheadMs_ / measuredTests_ : 0;
        auto projected = [&](const cosearch::Search::WorkEstimate &work) {
            const qint64 futureTests = work.tests + trial_->tests.size() - testIndex_ - 1;
            // 2.5 seconds kernel debounce per trial; unknown helper latency and
            // restoration are excluded rather than invented.
            // The search does not know the own test that ends every verification round.
            const qint64 own = work.trials ? ownTestMinutes() * 60 : 0;
            return current + work.seconds + own + (futureTests * overhead + (qint64(work.trials)+1)*2500)/1000;
        };
        if (passForecast_) details += QStringLiteral("\n") + tr("If current and later trials pass: %1").arg(duration(projected(*passForecast_)));
        if (failForecast_) details += QStringLiteral("\n") + tr("If current trial fails and later trials pass: %1").arg(duration(projected(*failForecast_)));
        details += QStringLiteral("\n") + tr("Conditional estimates only. Retries, helper latency and restoration are unknown.");
        estimate_->setText(progress + QStringLiteral("\n") + details);
        return;
    }
    const auto level = levelFrom(level_->currentData().toString()).value_or(Level::Fast);
    int cores = 0;
    QList<int> starts;
    for (const Core &c : coresOf(ryzen::detect())) {
        if (perCore && excluded_.contains(coreKey(c.ccd, c.slot))) continue;
        ++cores;
        starts << starts_.value(coreKey(c.ccd, c.slot), DEFAULT_START);
    }
    const int m = Search::estimateMinutes(mode, level, std::max(cores, 1), limit_->value(), tuning(), starts,
                                            cotest::find(testPreset_->currentData().toString())) + ownTestMinutes();
    estimate_->setText(tr("Roughly %1 h %2 min for %3 cores (depends on where the offsets fail).").arg(m / 60).arg(m % 60, 2, 10, QLatin1Char('0')).arg(cores));
}

void CoSearchDialog::updateForecast() {
    passForecast_.reset(); failForecast_.reset();
    if (!search_ || !trial_) return;
    passForecast_ = search_->remainingIfPass(true);
    failForecast_ = search_->remainingIfPass(true, true);
}

void CoSearchDialog::applyTuning() {
    if (!running_ || resetting_ || abort_ || !search_ || !search_->perCoreSearching()) return;
    if (!trial_) { note(tr("Changing steps is only available while a candidate is pending.")); return; }
    const Tuning previous = search_->tuning();
    if (!search_->setTuning(tuning())) return;
    if (!writeJournal()) {
        search_->setTuning(previous);
        step_->setValue(previous.step); refine_->setChecked(previous.refine);
        note(tr("Could not save updated CO steps; previous safe tuning retained."), theme::DANGER);
        return;
    }
    saveSettings();
    updateForecast();
    updateEstimate();
    note(tr("Updated future per-core trials: step %1. Current test unchanged.").arg(tuning().step), theme::INFO);
}

void CoSearchDialog::reloadPresets() {
    const QString keep = preset_->currentData().toString();
    const QSignalBlocker block(preset_);
    preset_->clear();
    preset_->addItem(tr("(manual: edit Start in the table)"), QString());
    for (const QString &f : QDir(ryzen::profilesDir()).entryList({"*.json"}, QDir::Files, QDir::Name)) {
        const QString n = f.chopped(5);
        preset_->addItem(n, n);
    }
    preset_->setCurrentIndex(std::max(0, preset_->findData(keep)));
}

void CoSearchDialog::reloadTestPresets() {
    const QString keep = testPreset_->currentData().toString();
    {
        const QSignalBlocker block(testPreset_);
        testPreset_->clear();
        testPreset_->addItem(tr("Built-in (30 min)"), QString());
        testPreset_->setItemData(0, tr("Single cores with boost / idle changes, all cores at the power limit, and one thread jumping between the cores."), Qt::ToolTipRole);
        const int cores = std::max<int>(1, int(coresOf(ryzen::detect()).size()));
        for (const cotest::Preset &p : cotest::load()) {
            testPreset_->addItem(QStringLiteral("%1 · %2").arg(p.name, cotest::duration(cotest::seconds(p, cores))), p.name);
            QStringList steps;
            for (const cotest::Step &s : p.steps)
                steps << tr("%1, %2: %3 min").arg(CpuStressBox::loadName(s.load), s.perCore ? tr("per core") : tr("all cores")).arg(s.minutes);
            if (p.rounds > 1) steps << tr("%n round(s)", nullptr, p.rounds);
            testPreset_->setItemData(testPreset_->count() - 1, steps.join('\n'), Qt::ToolTipRole);
        }
        testPreset_->setCurrentIndex(std::max(0, testPreset_->findData(keep)));
        testPreset_->setToolTip(tr("The tests that prove the whole curve, at the end of a search and for Verify a profile. "
                                   "Put your own set together under Health → Curve Stability → CO Search Presets."));
    }
    if (!keep.isEmpty() && testPreset_->currentIndex() == 0 && !operationActive())
        note(tr("The test preset '%1' no longer exists: the built-in verification is chosen.").arg(keep), theme::WARN);
    updateEstimate();
}

bool CoSearchDialog::chosenTests(std::optional<cotest::Preset> *tests) {
    tests->reset();
    const QString name = testPreset_->currentData().toString();
    if (name.isEmpty()) return true;
    *tests = cotest::find(name);
    if (!*tests) {
        QMessageBox::warning(this, tr("Verification tests"), tr("The test preset '%1' could not be read. Choose another one.").arg(name));
        return false;
    }
    QStringList missing;
    for (const cotest::Step &s : (*tests)->steps)
        if (!testLoads_.contains(s.load) && !missing.contains(CpuStressBox::loadName(s.load))) missing << CpuStressBox::loadName(s.load);
    if (missing.isEmpty()) return true;
    QMessageBox::warning(this, tr("Verification tests"),
        tr("This CPU cannot run these tests of the preset '%1': %2. Remove them from the preset, or choose another one.").arg(name, missing.join(QStringLiteral(", "))));
    return false;
}

void CoSearchDialog::applyPreset(const QString &name) {
    // Same file format as Ryzen Curve → Save Profile (see RyzenTab::loadProfile).
    QFile f(ryzen::profilesDir() + '/' + name + ".json");
    QJsonParseError pe;
    const QJsonDocument doc = f.open(QIODevice::ReadOnly) && f.size() <= 256 * 1024
        ? QJsonDocument::fromJson(f.readAll(), &pe) : QJsonDocument();
    if (!doc.isObject()) {
        note(tr("Preset '%1' could not be read; the Start values were not changed.").arg(name), theme::DANGER);
        preset_->setCurrentIndex(0);
        return;
    }
    const QJsonObject d = doc.object();
    QHash<int, int> values;
    QSet<int> disabled;
    for (const QJsonValue &v : d.value("cores").toArray()) {
        const QJsonObject c = v.toObject();
        if (c.value("ccx").toInt() != 0) continue;
        const int key = coreKey(c.value("ccd").toInt(), c.contains("slot") ? c.value("slot").toInt() : c.value("core").toInt());
        if (c.value("disabled").toBool()) disabled.insert(key);
        else if (c.value("coper").isDouble()) values.insert(key, c.value("coper").toInt());
    }
    const QJsonValue coall = d.value("coall");
    QStringList fromAll, fromStock, positive, off;
    for (const Core &c : coresOf(ryzen::detect())) {
        const int key = coreKey(c.ccd, c.slot);
        const QString id = QStringLiteral("CCD%1/%2").arg(c.ccd).arg(c.slot);
        if (disabled.contains(key)) { excluded_.insert(key); starts_[key] = 0; off << id; continue; }
        excluded_.remove(key);
        int v = 0;
        if (values.contains(key)) v = values.value(key);
        else if (coall.isDouble()) { v = coall.toInt(); fromAll << id; }
        else fromStock << id;
        if (v > 0) { positive << id; v = 0; }
        starts_[key] = std::max(v, ryzen::coFloor());
    }
    note(tr("Preset '%1' loaded into the Start column.").arg(name), theme::OK);
    if (!fromAll.isEmpty()) note(tr("No per-core value, all-core value %1 used: %2").arg(coall.toInt()).arg(fromAll.join(", ")));
    if (!fromStock.isEmpty()) note(tr("No value in the preset, starting one step below stock: %1").arg(fromStock.join(", ")));
    if (!positive.isEmpty()) note(tr("Positive offsets start at 0: %1").arg(positive.join(", ")));
    if (!off.isEmpty()) note(tr("Disabled in the preset, unticked (stay at stock): %1").arg(off.join(", ")));
    saveSettings();
    refreshTable();
    updateEstimate();
}

void CoSearchDialog::loadSettings() {
    reloadPresets();
    reloadTestPresets();
    scene_->addItem(tr("(keep the current settings)"), QString());
    if (scenes::builtin(scenes::coVerificationName())) {
        const auto own = scenes::load(scenes::coVerificationName()).value_or(scenes::Scene{});
        QStringList sets;
        if (!own.platformProfile.isEmpty()) sets << tr("Power profile: %1").arg(HomeTab::profileLabel(own.platformProfile));
        if (own.tuning.kind == scenes::Choice::Profile) sets << tr("Optimizations preset: %1 (boost and every idle state on, machine checks read every 10 s)").arg(own.tuning.name);
        scene_->addItem(tr("%1 (read-only)").arg(own.name), own.name);
        scene_->setItemData(1, tr("Made for testing offsets; it cannot be changed. The power profile and the optimizations from before the search come back afterwards.")
                                   + QStringLiteral("\n") + sets.join('\n'), Qt::ToolTipRole);
    }
    for (const QString &n : scenes::names()) {
        // Resolved (layers and parents included), and only what a tracked apply runs whole: the same test as applyTracked.
        const auto draft = scenes::load(n);
        const auto s = draft ? scenes::resolve(*draft) : std::nullopt;
        if (s && s->cpu.kind != scenes::Choice::Profile && scenes::trackable(*s)) { scene_->addItem(n, n); continue; }  // a CO profile would replace the trials
        // Listed all the same: a list without the user's own scenes looks broken.
        scene_->addItem(n);
        const int row = scene_->count() - 1;
        scene_->setItemData(row, !s ? tr("This scene cannot be loaded.")
                                    : s->cpu.kind == scenes::Choice::Profile ? tr("Not usable here: it applies a CPU curve, which would replace the values under test.")
                                                                             : tr("Not usable here: it has Scene options (display mode, effects, commands or automatic actions) that a search cannot run."), Qt::ToolTipRole);
        if (auto *model = qobject_cast<QStandardItemModel *>(scene_->model())) model->item(row)->setEnabled(false);
    }
    QFile f(settingsPath());
    if (!f.open(QIODevice::ReadOnly) || f.size() > 65536) return;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    mode_->setCurrentIndex(std::max(0, mode_->findData(o.value("mode").toString() == "per" ? int(Mode::PerCore) : int(Mode::AllCore))));
    level_->setCurrentIndex(std::max(0, level_->findData(o.value("level").toString())));
    limit_->setValue(o.value("limit").toInt(limit_->value()));
    allStart_->setValue(o.value("all_core_start").toInt(allStart_->value()));
    step_->setValue(o.value("step").toInt(step_->value())); refine_->setChecked(o.value("refine").toBool());
    ownCommand_->setText(o.value("own_command").toString()); ownMinutes_->setValue(o.value("own_minutes").toInt(ownMinutes_->value()));
    for (const QJsonValue &v : o.value("excluded").toArray())
        excluded_.insert(coreKey(v.toObject().value("ccd").toInt(), v.toObject().value("slot").toInt()));
    for (const QJsonValue &v : o.value("starts").toArray()) {
        const QJsonObject c = v.toObject();
        starts_.insert(coreKey(c.value("ccd").toInt(), c.value("slot").toInt()), std::clamp(c.value("value").toInt(), ryzen::coFloor(), 0));
    }
    preset_->setCurrentIndex(std::max(0, preset_->findData(o.value("preset").toString())));
    scene_->setCurrentIndex(std::max(0, scene_->findData(o.value("scene").toString())));
    const QString tests = o.value("test_preset").toString();
    testPreset_->setCurrentIndex(std::max(0, testPreset_->findData(tests)));
    if (!tests.isEmpty() && testPreset_->currentIndex() == 0)
        note(tr("The test preset '%1' no longer exists: the built-in verification is chosen.").arg(tests), theme::WARN);
}

void CoSearchDialog::saveSettings() const {
    QJsonArray excluded, starts;
    for (int key : excluded_) excluded << QJsonObject{{"ccd", key / 1000}, {"slot", key % 1000}};
    for (auto it = starts_.cbegin(); it != starts_.cend(); ++it)
        starts << QJsonObject{{"ccd", it.key() / 1000}, {"slot", it.key() % 1000}, {"value", it.value()}};
    QDir().mkpath(QFileInfo(settingsPath()).path());
    QSaveFile f(settingsPath());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(QJsonObject{{"mode", Mode(mode_->currentData().toInt()) == Mode::PerCore ? "per" : "all"},
                                      {"level", level_->currentData().toString()}, {"limit", limit_->value()},
                                      {"all_core_start", allStart_->value()}, {"step", step_->value()}, {"refine", refine_->isChecked()},
                                      {"own_command", ownCommand_->text()}, {"own_minutes", ownMinutes_->value()},
                                      {"excluded", excluded}, {"starts", starts}, {"preset", preset_->currentData().toString()},
                                      {"scene", scene_->currentData().toString()}, {"test_preset", testPreset_->currentData().toString()}}).toJson());
    f.commit();
}

bool CoSearchDialog::writeJournal() {
    if (!search_ || bootId_.isEmpty()) return false;
    QDir().mkpath(stateDir());
    // v3 stores the ALREADY selected candidate and whether it is still pending. On reboot,
    // report(false) updates exactly that candidate. A resolved journal must NOT replay it.
    QJsonObject peaks;
    for (auto it = peakMhz_.cbegin(); it != peakMhz_.cend(); ++it) peaks.insert(QString::number(it.key()), it.value());
    const QByteArray data = QJsonDocument(QJsonObject{{"version", 3}, {"boot", bootId_},
        {"search", search_->save()}, {"pending", trial_.has_value()},
        {"trial", trial_ ? trialSignature_ : QJsonObject{}},
        {"dispatch", trial_ ? trialEvidence_ : QJsonObject{}},
        {"scene", scene_->currentData().toString()}, {"prior_scene", priorScene_},
        {"before", before_.known ? QJsonObject{{"platform_profile", before_.platformProfile}, {"tuning", before_.tuning.name}} : QJsonObject{}},
        {"reboots", hardReboots_}, {"attempts", attempts_}, {"evidence", evidence_}, {"active_cpu", activeCpu_},
        {"peaks", peaks}, {"verify_profile", verifiedProfile_}, {"clean_exit", cleanExit_}}).toJson(QJsonDocument::Compact);
    return corecovery::commit(journalPath(), journalSnapshot_, data);
}

bool CoSearchDialog::acAvailable() {
    if (scenes::onAc() == std::optional<bool>(false)) {
        QMessageBox::warning(this, tr("On battery"), tr("Connect the charger first. CO Search runs on AC power only."));
        return false;
    }
    return true;
}

// No helper writes or recovery mutation here. Do not resume from a late,
// failed, cancelled or malformed capability reply.
void CoSearchDialog::probeTools(std::function<void(bool)> then) {
    if (preparing_ || running_ || recoveryBusy_ || perfTest_) return;
    if (privileged::resourceActive(QStringLiteral("ryzen-co-helper"))) {
        QMessageBox::warning(this,tr("Search locked"),tr("A CPU curve helper is still running. Wait for it to exit before starting or resuming."));
        then(false); return;
    }
    if (const auto own = ownTest(ownCommand_->text(), ownMinutes_->value()); own && (geteuid() == 0 || QStandardPaths::findExecutable(own->args.first()).isEmpty())) {
        QMessageBox::warning(this, tr("Own test"), geteuid() == 0 ? tr("Your own test never runs as root: clear it, or start Centurion as your user.")
                                                                  : tr("'%1' was not found or cannot be run. Correct or clear your own test.").arg(own->args.first()));
        then(false); return;
    }
    testProgram_ = QStandardPaths::findExecutable("centurion-cpustress");
    if (testProgram_.isEmpty() || !QFileInfo(privileged::helperPath("ryzen-co-helper")).isExecutable()) {
        QMessageBox::warning(this, tr("Missing tools"), tr("Install centurion-cpustress and ryzen-co-helper first."));
        then(false); return;
    }
    preparing_ = true; probeCancelled_ = false;
    operations::notifyChanged();
    const bool goWas = go_->isEnabled(), verifyWas = verifyBtn_->isEnabled(), guardsWas = guardsBtn_->isEnabled(), stopWas = stop_->isEnabled();
    go_->setEnabled(false); verifyBtn_->setEnabled(false); guardsBtn_->setEnabled(false); stop_->setEnabled(true);
    note(tr("Checking CPU stress tool capabilities…"));
    auto *p = new QProcess(this); toolProbe_ = p;
    consolelog::watch(p);
    auto out = std::make_shared<QByteArray>();
    auto overflow = std::make_shared<bool>(false);
    auto timedOut = std::make_shared<bool>(false);
    auto drain = [p,out,overflow] {
        const auto chunk = p->readAllStandardOutput(); p->readAllStandardError();
        if (chunk.size() > 65536 - out->size()) { *overflow = true; p->kill(); }
        else if (!*overflow) out->append(chunk);
    };
    auto finish = [this,p,out,overflow,timedOut,drain,then,goWas,verifyWas,guardsWas,stopWas](bool exitedOk) {
        if (toolProbe_ != p) return;
        drain();
        const bool cancelled = probeCancelled_;
        const auto doc = QJsonDocument::fromJson(*out);
        const auto loads = doc.object().value("loads").toObject();
        toolProbe_ = nullptr; p->deleteLater(); preparing_ = false;
        operations::notifyChanged();
        go_->setEnabled(goWas); verifyBtn_->setEnabled(verifyWas); guardsBtn_->setEnabled(guardsWas); stop_->setEnabled(stopWas);
        if (cancelled) { note(tr("CPU stress tool capability check cancelled.")); then(false); return; }
        if (!exitedOk || *overflow || *timedOut || !doc.isObject() || !loads.value("power").isBool() || !loads.value("hop").isBool()) {
            QMessageBox::warning(this,tr("Outdated centurion-cpustress"),tr("The CPU stress tool did not return the loads this version needs (power, hop). Check that it matches this Centurion version."));
            then(false); return;
        }
        if (!loads.value("power").toBool()) {
            QMessageBox::warning(this,tr("CPU not supported"),tr("This CPU has no AVX2 / FMA, which the verification's power load needs.")); then(false); return;
        }
        testLoads_.clear();
        for (auto it = loads.begin(); it != loads.end(); ++it) if (it->toBool()) testLoads_ << it.key();
        if (privileged::resourceActive(QStringLiteral("ryzen-co-helper"))) {
            QMessageBox::warning(this,tr("Search locked"),tr("A CPU curve helper is still running. Wait for it to exit before starting or resuming.")); then(false); return;
        }
        then(acAvailable());
    };
    connect(p,&QProcess::readyReadStandardOutput,this,drain);
    connect(p,&QProcess::readyReadStandardError,this,[p]{ p->readAllStandardError(); });
    connect(p,&QProcess::finished,this,[finish](int code,QProcess::ExitStatus status){ finish(code == 0 && status == QProcess::NormalExit); });
    connect(p,&QProcess::errorOccurred,this,[finish](QProcess::ProcessError e){ if(e == QProcess::FailedToStart) finish(false); });
    QTimer::singleShot(10000,p,[this,p,timedOut]{ if (toolProbe_ == p && p->state() != QProcess::NotRunning) { *timedOut = true; p->kill(); } });
    p->start(testProgram_,{QStringLiteral("info")});
}

void CoSearchDialog::showAttemptHistory() {
    // Snapshot only: opening this inspector cannot change the active candidate or journal.
    auto *dlg = new QDialog(this);
    dlg->setObjectName(QStringLiteral("coTrialHistory"));
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(tr("CO Search — Trial History"));
    dlg->resize(820, 480);
    auto *layout = new QVBoxLayout(dlg);
    auto *summary = new QLabel(tr("Snapshot: %1 recorded trials, %2 suspected reboots. Passing a trial is not proof of long-term stability.")
        .arg(attempts_.size()).arg(hardReboots_));
    summary->setTextFormat(Qt::PlainText);
    summary->setWordWrap(true);
    layout->addWidget(summary);
    auto *filter = new QLineEdit;
    filter->setPlaceholderText(tr("Filter by core, candidate, result or evidence…"));
    layout->addWidget(filter);
    auto *history = new QTableWidget(attempts_.size(), 5);
    history->setHorizontalHeaderLabels({tr("Time"), tr("Core"), tr("Candidate"), tr("Result"), tr("Evidence")});
    history->setEditTriggers(QAbstractItemView::NoEditTriggers);
    history->setSelectionBehavior(QAbstractItemView::SelectRows);
    history->verticalHeader()->hide();
    history->horizontalHeader()->setStretchLastSection(true);
    const auto cores = search_ ? search_->cores() : QList<Core>{};
    for (int i = 0; i < attempts_.size(); ++i) {
        const auto a = attempts_.at(i).toObject();
        const int idx = a.value("core").toInt(-1);
        QString core = tr("Whole curve / unknown");
        if (idx >= 0 && idx < cores.size()) core = QStringLiteral("CCD %1 / %2").arg(cores[idx].ccd).arg(cores[idx].slot);
        const QString candidate = a.value("what").toString();
        const QString result = a.value("pass").toBool() ? tr("Passed") : tr("Failed / interrupted");
        const QString evidence = a.value("note").toString() + QStringLiteral(" ") + a.value("logs").toString();
        const QStringList cells{QDateTime::fromSecsSinceEpoch(a.value("t").toInteger()).toLocalTime().toString(Qt::ISODate), core, candidate, result, evidence.trimmed()};
        for (int c = 0; c < cells.size(); ++c) {
            auto *item = new QTableWidgetItem(cells[c]);
            item->setToolTip(cells[c]);
            history->setItem(i, c, item);
        }
        history->item(i, 3)->setForeground(QColor(a.value("pass").toBool() ? theme::OK : theme::DANGER));
    }
    for (int c = 0; c < 4; ++c) history->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    connect(filter, &QLineEdit::textChanged, history, [history](const QString &q) {
        for (int r = 0; r < history->rowCount(); ++r) {
            bool match = q.trimmed().isEmpty();
            for (int c = 0; c < history->columnCount(); ++c) match |= history->item(r, c)->text().contains(q.trimmed(), Qt::CaseInsensitive);
            history->setRowHidden(r, !match);
        }
    });
    layout->addWidget(history, 1);
    auto *evidenceBtn = new QPushButton(tr("CCD Evidence and Decision Timeline")); layout->addWidget(evidenceBtn);
    QJsonArray topology;
    const auto snapshotValues=search_?search_->values():QList<int>{};
    if (search_) for (int i=0;i<cores.size();++i) {
        const auto &c=cores.at(i); QJsonObject row{{"ccd",c.ccd},{"slot",c.slot},{"value",snapshotValues.value(i)}};
        if(search_->mode()==Mode::PerCore){const auto st=search_->coreState(i);row["excluded"]=st.excluded;row["walk_done"]=st.done;}
        topology.append(row);
    }
    QJsonObject snapshot{{"mode",search_&&search_->mode()==Mode::PerCore?"per":"all"},{"topology",topology},{"attempts",attempts_}};
    if(trial_&&!trialEvidence_.isEmpty()){auto current=trialEvidence_;current["what"]=trial_->what;snapshot["unresolved_event"]=current;}
    connect(evidenceBtn,&QPushButton::clicked,dlg,[dlg,snapshot]{showEvidence(dlg,snapshot);});
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(close, &QDialogButtonBox::rejected, dlg, &QDialog::close);
    layout->addWidget(close);
    dlg->show();
}

void CoSearchDialog::showSessionArchive() {
    const QString archivePath = stateDir() + QStringLiteral("/co-search-runs.json");
    auto entries = coarchive::read(archivePath);
    if (!entries) { QMessageBox::warning(this, tr("Session archive"), tr("The archive is unreadable, oversized or incompatible.")); return; }
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("coSessionArchive")); dlg.setWindowTitle(tr("Session archive")); dlg.resize(850, 540);
    auto *layout = new QVBoxLayout(&dlg);
    auto *hint = new QLabel(tr("Historical evidence only. A completed search is not proof of long-term stability. Legacy sessions may lack physical topology."));
    hint->setWordWrap(true); layout->addWidget(hint);
    auto *pick = new QComboBox; layout->addWidget(pick);
    auto *filter = new QLineEdit; filter->setPlaceholderText(tr("Filter CCD, core or candidate…")); filter->setClearButtonEnabled(true); layout->addWidget(filter);
    auto *table = new QTableWidget; table->setColumnCount(6);
    table->setHorizontalHeaderLabels({tr("CCD"), tr("Core"), tr("Logical CPUs"), tr("CO"), tr("Walk state"), tr("Last failed")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); TableFit::apply(table);
    layout->addWidget(table, 1);
    auto *details = new QPlainTextEdit; details->setReadOnly(true); layout->addWidget(details, 1);
    auto refill = [&] {
    const QSignalBlocker blocker(pick); pick->clear();
    for (qsizetype i = entries->size(); i > 0; --i) {
        const auto r = entries->at(i - 1).toObject();
        pick->addItem(QDateTime::fromSecsSinceEpoch(r.value("t").toInteger()).toLocalTime().toString(Qt::ISODate)
            + QStringLiteral(" · ") + (r.value("complete").toBool() ? tr("Completed") : tr("Incomplete")), int(i - 1));
    }
    };
    auto render = [&] {
        table->setRowCount(0);
        if (pick->currentIndex() < 0) { details->setPlainText(tr("No saved sessions.")); return; }
        const auto r = entries->at(pick->currentData().toInt()).toObject();
        auto unknown = tr("Unknown");
        for (const auto &v : r.value("topology").toArray()) {
            const auto core = v.toObject();
            QStringList cpus; for (const auto &cpu : core.value("cpus").toArray()) cpus << QString::number(cpu.toInt(-1));
            auto number = [&](const char *key) { return core.value(QLatin1String(key)).isDouble() ? QString::number(core.value(QLatin1String(key)).toInt()) : unknown; };
            const auto state = core.value("excluded").toBool() ? tr("Excluded") : !core.value("walk_done").isBool() ? unknown : core.value("walk_done").toBool() ? tr("Walk completed") : tr("Incomplete");
            const QStringList cells{number("ccd"), number("slot"), cpus.join(' '), number("value"), state, number("failed")};
            const int row = table->rowCount(); table->insertRow(row);
            for (int c = 0; c < cells.size(); ++c) table->setItem(row, c, new QTableWidgetItem(cells.at(c)));
            table->setRowHidden(row, !cells.join(QLatin1Char(' ')).contains(filter->text().trimmed(), Qt::CaseInsensitive));
        }
        const auto verified = r.value("verification_passed");
        details->setPlainText(tr("Boot: %1\nBIOS: %2\nReset confirmed: %3\nTrials retained: %4 · omitted: %5\n%6")
            .arg(r.value("boot").toString(), r.value("bios").toString(), r.value("reset_ok").toBool() ? tr("Yes") : tr("No / unknown"))
            .arg(r.value("attempts").toArray().size()).arg(r.value("omitted_attempts").toInt()).arg(r.value("notes").toString())
            + QStringLiteral("\n") + tr("Whole-curve verification passed: %1").arg(!verified.isBool() ? unknown : verified.toBool() ? tr("Yes") : tr("No / unknown")));
    };
    connect(pick, &QComboBox::currentIndexChanged, &dlg, render);
    connect(filter, &QLineEdit::textChanged, &dlg, render); refill(); render();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); layout->addWidget(buttons);
    auto *exportBtn = buttons->addButton(tr("Export selected session…"), QDialogButtonBox::ActionRole);
    auto *deleteBtn = buttons->addButton(tr("Delete selected session…"), QDialogButtonBox::ActionRole);
    auto *compareBtn = buttons->addButton(tr("Compare sessions…"), QDialogButtonBox::ActionRole);
    auto *evidenceBtn = buttons->addButton(tr("CCD Evidence and Decision Timeline"), QDialogButtonBox::ActionRole);
    connect(evidenceBtn,&QPushButton::clicked,&dlg,[&] {
        if (pick->currentIndex() >= 0) showEvidence(&dlg, entries->at(pick->currentData().toInt()).toObject());
    });
    connect(exportBtn,&QPushButton::clicked,&dlg,[&] {
        if (pick->currentIndex()<0) return;
        const auto record=entries->at(pick->currentData().toInt()).toObject();
        if (QMessageBox::question(&dlg,tr("Session archive"),tr("Historical logs may contain private system details. Export this frozen record?"),QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        QString filter;
        auto path=QFileDialog::getSaveFileName(&dlg,tr("Export selected session…"),QStringLiteral("co-session-export"),QStringLiteral("JSON (*.json);;Phoronix XML (*.xml);;Markdown (*.md)"),&filter);
        if (path.isEmpty()) return;
        // The extension selects the format: without a known one, take the chosen file type's.
        if (!QStringList{"json","xml","md"}.contains(QFileInfo(path).suffix().toLower()))
            path+=filter.contains("*.xml")?QStringLiteral(".xml"):filter.contains("*.md")?QStringLiteral(".md"):QStringLiteral(".json");
        // Never let an export overwrite recovery state (including aliases or links).
        const auto target=QFileInfo(path); const auto state=QFileInfo(stateDir()).canonicalFilePath();
        const auto parent=QFileInfo(target.absolutePath()).canonicalFilePath();
        if (state.isEmpty() || parent.isEmpty() || parent==state || parent.startsWith(state+QLatin1Char('/')) || target.isSymLink() || target.exists()) {
            QMessageBox::warning(&dlg,tr("Session archive"),tr("Choose a new export file outside Centurion state.")); return;
        }
        QByteArray bytes;
        if (path.endsWith(".md",Qt::CaseInsensitive)) {
            // Export fixed labels and numeric fields only. Do not render archive text as markup.
            QString md=QStringLiteral("# Centurion CO Search\n\n");
            md+=tr("Unexpected reboots: %1").arg(record.value("reboots").toInt());
            md+=QStringLiteral("\n\n")+tr("Verification passed: %1").arg(record.value("verification_passed").toBool()?tr("Yes"):tr("No"));
            md+=QStringLiteral("\n\n")+tr("Stock reset confirmed: %1").arg(record.value("reset_ok").toBool()?tr("Yes"):tr("No"));
            md+=QStringLiteral("\n\n| # | Core index | CO | Planned seconds | Result |\n|---:|---:|---:|---:|---|\n");
            int number=0;
            for (const auto &v:record.value("attempts").toArray()) {
                const auto a=v.toObject();
                auto cell=[&](const char *key) {
                    return a.value(key).isDouble()?QString::number(a.value(key).toInt()):QStringLiteral("—");
                };
                const auto result=a.value("observed_result").toString();
                const QString status=result=="interrupted"?tr("Interrupted"):
                    !a.value("pass").isBool()?tr("Unknown"):a.value("pass").toBool()?tr("Pass"):tr("Fail");
                md+=QStringLiteral("| %1 | %2 | %3 | %4 | %5 |\n")
                    .arg(++number).arg(cell("core"),cell("value"),cell("planned_seconds"),status);
            }
            bytes=md.toUtf8();
        } else if (path.endsWith(".xml", Qt::CaseInsensitive)) {
            QXmlStreamWriter xml(&bytes);
            xml.setAutoFormatting(true);
            xml.writeStartDocument();
            xml.writeStartElement("PhoronixTestSuite");
            xml.writeStartElement("Generated");
            xml.writeTextElement("Title", "Centurion CO Search");
            xml.writeTextElement("Description", record.value("id").toString());
            xml.writeEndElement();
            xml.writeStartElement("System");
            xml.writeTextElement("Identifier", record.value("id").toString());
            xml.writeTextElement("Hardware", record.value("cpu_model").toString());
            xml.writeTextElement("Software", record.value("bios").toString());
            xml.writeEndElement();
            xml.writeStartElement("Result");
            xml.writeTextElement("Identifier","local/centurion-co-1.0.0");
            xml.writeTextElement("Title","CO search attempts");
            xml.writeTextElement("Scale","Attempts");
            xml.writeTextElement("DisplayFormat","BAR_GRAPH");
            xml.writeStartElement("Data");
            xml.writeStartElement("Entry");
            xml.writeTextElement("Identifier",record.value("id").toString());
            xml.writeTextElement("Value",QString::number(record.value("attempts").toArray().size()));
            xml.writeEndElement(); xml.writeEndElement(); xml.writeEndElement();
            auto metric=[&](const QString &title,const QString &scale,int value) {
                xml.writeStartElement("Result");
                xml.writeTextElement("Identifier","local/centurion-co-1.0.0");
                xml.writeTextElement("Title",title);
                xml.writeTextElement("Scale",scale);
                xml.writeTextElement("DisplayFormat","BAR_GRAPH");
                xml.writeStartElement("Data");
                xml.writeStartElement("Entry");
                xml.writeTextElement("Identifier",record.value("id").toString());
                xml.writeTextElement("Value",QString::number(value));
                xml.writeEndElement(); xml.writeEndElement(); xml.writeEndElement();
            };
            metric("Unexpected reboots","Reboots",record.value("reboots").toInt());
            metric("Verification passed","Boolean",int(record.value("verification_passed").toBool()));
            if (record.value("verification_passed").toBool() && record.value("reset_ok").toBool())
                for (const auto &v:record.value("topology").toArray()) {
                    const auto core=v.toObject();
                    if (!core.value("excluded").toBool() && core.value("value").isDouble())
                        metric(QStringLiteral("CCD %1 slot %2").arg(core.value("ccd").toInt()).arg(core.value("slot").toInt()),
                               "CO points",core.value("value").toInt());
                }
            const auto stock=record.value("initial_stock_chunks").toObject();
            for (auto it=stock.constBegin();it!=stock.constEnd();++it)
                metric(QStringLiteral("Stock CPU %1").arg(it.key()),"Chunks per 5 s",it.value().toInt());
            xml.writeEndDocument();
            if (xml.hasError()) { QMessageBox::warning(&dlg,tr("Session archive"),tr("XML export failed.")); return; }
        } else bytes=coarchive::encode(QJsonArray{record});
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly|QIODevice::NewOnly) || !out.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner) || out.write(bytes)!=bytes.size() || !out.flush())
            QMessageBox::warning(&dlg,tr("Session archive"),tr("Could not export session."));
    });
    connect(deleteBtn,&QPushButton::clicked,&dlg,[&] {
        if (running_ || resetting_ || pick->currentIndex()<0) return;
        const int index=pick->currentData().toInt();
        if (QMessageBox::question(&dlg,tr("Session archive"),tr("Delete this historical session only? The recovery journal and crash guards are not changed."),QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        if (running_ || resetting_ || !coarchive::remove(archivePath,*entries,index)) {
            QMessageBox::warning(&dlg,tr("Session archive"),tr("Archive changed or could not be saved. Reopen the archive.")); return;
        }
        entries->removeAt(index); refill(); render();
    });
    connect(compareBtn,&QPushButton::clicked,&dlg,[&] {
        if (pick->currentIndex()<0 || entries->size()<2) return;
        const auto a=entries->at(pick->currentData().toInt()).toObject();
        QDialog comparison(&dlg); comparison.setObjectName(QStringLiteral("coSessionComparison")); comparison.setWindowTitle(tr("Compare sessions…")); comparison.resize(680,480);
        auto *v=new QVBoxLayout(&comparison); auto *other=new QComboBox; v->addWidget(other);
        for(int i=0;i<pick->count();++i) if(i!=pick->currentIndex()) other->addItem(pick->itemText(i),pick->itemData(i));
        auto *output=new QPlainTextEdit; output->setReadOnly(true); v->addWidget(output,1);
        auto update=[&] {
            const auto b=entries->at(other->currentData().toInt()).toObject();
            output->setPlainText(coarchive::compare(a,b).join(QLatin1Char('\n')));
        };
        connect(other,&QComboBox::currentIndexChanged,&comparison,update); update();
        auto *close=new QDialogButtonBox(QDialogButtonBox::Close); v->addWidget(close); connect(close,&QDialogButtonBox::rejected,&comparison,&QDialog::reject); comparison.exec();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); dlg.exec();
}

void CoSearchDialog::refreshTable() {
    // Before any search: the detected cores, so they can be ticked off; afterwards the search's own.
    const QList<Core> cores = search_ ? search_->cores() : coresOf(ryzen::detect());
    const QList<int> v = search_ ? search_->values() : QList<int>(cores.size(), 0);
    const bool perCore = search_ ? search_->mode() == Mode::PerCore : Mode(mode_->currentData().toInt()) == Mode::PerCore;
    // The ticks are the selection for the NEXT search, editable whenever no search is running.
    const bool pickable = !running_ && Mode(mode_->currentData().toInt()) == Mode::PerCore;
    const QHash<int, int> guards = search_ ? QHash<int, int>{} : crashGuardMap(readCrashGuards().value_or(QJsonArray{}));
    QList<int> ranks;
    for (const Core &c : cores) ranks << c.rank;
    const QList<int> anomalies = search_ && perCore && search_->finished() ? coinsights::rankAnomalies(ranks, v) : QList<int>{};
    const QSignalBlocker block(table_);
    table_->setRowCount(cores.size());
    while (auto *item = coreMap_->takeAt(0)) { delete item->widget(); delete item; }
    QMap<int, int> ccdRows, ccdColumns;
    for (int i = 0; i < cores.size(); ++i) {
        const Core &c = cores[i];
        const int key = coreKey(c.ccd, c.slot);
        QStringList cpus;
        for (int x : c.cpus) cpus << QString::number(x);
        QString status;
        const char *tone = nullptr;  // colour of the Status cell (and the Result cell once a core is done)
        bool testing = false, excluded = false, done = false;
        if (search_ && perCore) {
            const Search::CoreState st = search_->coreState(i);
            const bool isolated = trial_ && search_->perCoreSearching();
            if (st.excluded) { status = tr("excluded (stock)"); tone = theme::MUTED; excluded = true; }
            else if (isolated && trial_->perCore.value(i) != 0) { status = tr("testing %1").arg(trial_->perCore[i]); tone = theme::ACCENT; testing = true; }
            else if (trial_ && !isolated && !trial_->perCore.isEmpty()) { status = search_->verification() ? tr("verification: %1").arg(search_->verification()->name) : tr("30-minute verification"); tone = theme::PURPLE; }
            else if (st.done && st.failed) { status = tr("done: %1 passed, %2 failed").arg(st.pass).arg(*st.failed); tone = theme::OK; done = true; }
            else if (st.done) { status = tr("done: %1").arg(st.pass); tone = theme::OK; done = true; }
            else if (st.failed && st.pass == 0) { status = tr("start failed, climbing; never %1 or below").arg(*st.failed); tone = theme::WARN; }
            else if (st.failed) { status = tr("searching, never %1 or below").arg(*st.failed); tone = theme::WARN; }
            else { status = tr("searching"); tone = theme::INFO; }
        } else if (!search_ && guards.contains(key)) {
            status = tr("crash guard: never %1 or below").arg(guards.value(key));
            tone = theme::DANGER;
        }
        // Read-only insights on a core's result (coinsights.h), in the Notes column; a flag turns it yellow.
        QStringList extra;
        bool flagged = false;
        if (search_ && v[i] < 0 && !testing) {
            if (done && peakMhz_.contains(i)) {
                const int rated = ratedMhz(c.cpus.first());
                if (const auto share = coinsights::boostShare(peakMhz_.value(i), rated); share && *share < coinsights::LOW_BOOST) {
                    extra << tr("low boost %1/%2 MHz").arg(peakMhz_.value(i)).arg(rated);
                    flagged = true;
                }
            }
            if (perf_.contains(i)) {
                extra << tr("perf %1 %").arg(perf_.value(i), 0, 'f', 1);
                flagged |= perf_.value(i) < coinsights::STRETCH_PERCENT;
            }
            if (anomalies.contains(i)) {
                extra << tr("CPPC: test longer");
                flagged = true;
            }
        }
        QStringList tried;  // this core's probes, oldest first
        for (const QJsonValue &a : std::as_const(attempts_))
            if (search_ && a.toObject().value("core").toInt(-1) == i)
                tried << QStringLiteral("%1 %2").arg(a.toObject().value("value").toInt()).arg(a.toObject().value("pass").toBool() ? u'✓' : u'✗');
        QStringList tip;
        if (flagged) tip << tr("low boost: never ran near its rated clock while tested alone, so its pass is weaker evidence.\n"
                               "perf below %1 %: slower than at stock (clock stretching or lower boost).\n"
                               "CPPC: deeper than every lower-ranked core, unusual for a top core.").arg(coinsights::STRETCH_PERCENT, 0, 'f', 0);
        if (c.rank >= 0) tip << tr("CPPC rank %1 (higher = better core)").arg(c.rank);
        if (!tried.isEmpty()) tip << tr("Tried: %1").arg(tried.join(QStringLiteral("   ")));
        auto *core = new QTableWidgetItem(QStringLiteral("CCD%1 / %2  (CPU %3)").arg(c.ccd).arg(c.slot).arg(cpus.join(',')));
        core->setData(Qt::UserRole, key);
        core->setFlags(pickable ? Qt::ItemFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable) : Qt::ItemFlags(Qt::ItemIsEnabled));
        // While a per-core search runs, show its own exclusions (a resumed search keeps the ones it started with).
        const bool unticked = running_ && search_ && perCore ? search_->coreState(i).excluded : excluded_.contains(key);
        if (pickable || (perCore && search_)) core->setCheckState(unticked ? Qt::Unchecked : Qt::Checked);
        table_->setItem(i, 0, core);
        // Start: editable for the next search; while one runs (or shows its result), the search's own.
        table_->removeCellWidget(i, 1);
        if (pickable) {
            auto *spin = new QSpinBox;
            spin->setRange(ryzen::coFloor(), 0);
            spin->setValue(starts_.value(key, DEFAULT_START));
            connect(spin, &QSpinBox::valueChanged, this, [this, key](int value) {
                starts_[key] = value;
                preset_->setCurrentIndex(0);  // edited by hand: no longer the preset as saved
                saveSettings();
                updateEstimate();
            });
            table_->setItem(i, 1, new QTableWidgetItem);
            table_->setCellWidget(i, 1, spin);
        } else {
            table_->setItem(i, 1, new QTableWidgetItem(search_ && perCore ? QString::number(search_->coreState(i).start) : QString()));
        }
        table_->setItem(i, 2, new QTableWidgetItem(search_ ? QString::number(v[i]) : QString()));
        table_->setItem(i, 3, new QTableWidgetItem(status));
        if (!ccdRows.contains(c.ccd)) {
            const int r = int(ccdRows.size()) * 2;
            ccdRows.insert(c.ccd, r); ccdColumns.insert(c.ccd, 0);
            coreMap_->addWidget(new QLabel(tr("CCD %1").arg(c.ccd)), r, 0, 1, 8);
        }
        const int col = ccdColumns[c.ccd]++;
        auto *tile = new QLabel(tr("Core %1: %2").arg(c.slot).arg(search_ ? QString::number(v[i]) : QStringLiteral("—")));
        const QString state = testing ? tr("Testing") : excluded ? tr("Excluded") : done ? tr("Search done") :
            status.isEmpty() ? tr("No per-core result") : tone == theme::DANGER ? tr("Guarded") : tone == theme::WARN ? tr("Backtracking") :
            tone == theme::PURPLE ? tr("Verifying") : tr("Searching");
        tile->setText(tile->text() + QLatin1Char('\n') + state);
        tile->setTextFormat(Qt::PlainText);
        tile->setToolTip(core->text() + QLatin1Char('\n') + status + QLatin1Char('\n') + tip.join(QLatin1Char('\n')));
        tile->setAccessibleName(tile->text() + QStringLiteral(" — ") + status);
        theme::setLiveSheet(tile, [tone] { return QStringLiteral("QLabel { border: 1px solid %1; color: %1; padding: 3px; }").arg(tone ? tone : theme::FG_DIM); });
        coreMap_->addWidget(tile, ccdRows.value(c.ccd) + 1, col);
        if (tone) setCoreTone(table_->item(i, 3), tone);
        table_->setItem(i, 4, new QTableWidgetItem(extra.join(QStringLiteral(" · "))));
        setCoreTone(table_->item(i, 4), flagged ? theme::WARN : theme::MUTED);
        if (done || testing) {
            QFont bold = table_->font();
            bold.setBold(true);
            table_->item(i, done ? 2 : 3)->setFont(bold);
            if (done) setCoreTone(table_->item(i, 2), theme::OK);
        }
        if (excluded) for (int col : {0, 2}) setCoreTone(table_->item(i, col), theme::MUTED);
        if (testing) {
            const QColor wash=coreTestingWash();
            for (int col = 0; col < 5; ++col) {
                auto *item=table_->item(i,col); item->setData(CoreTestingRole,true); item->setBackground(wash);
            }
        }
        if (!tip.isEmpty()) for (int col : {0, 2, 3, 4}) table_->item(i, col)->setToolTip(tip.join('\n'));
    }
    table_->resizeColumnsToContents();
}

std::optional<ryzen::Layout> CoSearchDialog::preflight(Mode mode) {
    if (!unlock::Manager::instance().unlocked() || running_ || perfTest_ || preparing_ || recoveryBusy_) return std::nullopt;
    if (!corecovery::journalAbsent(journalPath())) {
        // Never overwrite an unresolved crash history with a fresh, unguarded search.
        offerResume();
        return std::nullopt;
    }
    if (!acAvailable()) return std::nullopt;
    if (CurvePage::currentState("cpu") != "stock" || scenes::gameSessions() > 0) {
        QMessageBox::warning(this, tr("Search locked"), tr("Reset the CPU curve to stock and end game sessions before searching. Existing offsets must not be overwritten.")); return std::nullopt;
    }
    // Require a stock record to avoid silently overwriting a saved curve.
    // On hardware with live readback, this record comes from a verified write.
    QFile coState(QStringLiteral("/run/centurion/co-state.json"));
    const QJsonObject co = coState.open(QIODevice::ReadOnly) && coState.size() < (64LL << 10)
        ? QJsonDocument::fromJson(coState.readAll()).object() : QJsonObject{};
    const QJsonValue state = co.value("state");
    const QJsonObject recorded = state.toObject();
    const bool knownStock = state.toString() == QStringLiteral("reset") ||
        (recorded.size() == 1 && recorded.value("all").isDouble() && recorded.value("all").toInt(1) == 0);
    if (!knownStock) {
        QMessageBox::warning(this, tr("Cannot verify stock state"),
           tr("Use Ryzen Curve → Reset Curve Optimizer first. The helper must record a stock curve before this search.")); return std::nullopt;
    }
    const ryzen::Layout layout = ryzen::detect();
    // Only a per-core search writes by slot; the all-core one does not depend on the mapping.
    if (const QString why = mode == Mode::PerCore ? ryzen::slotMappingProblem(layout) : QString(); !why.isEmpty()) {
        QMessageBox::warning(this, tr("Core slots cannot be matched"), why); return std::nullopt;
    }
    if (mode == Mode::PerCore && !layout.parked.isEmpty()) {
        QMessageBox::warning(this, tr("CCD parked"), tr("A CCD is parked by Optimizations: its cores cannot be tested alone. Unpark it first.")); return std::nullopt;
    }
    return layout;
}

void CoSearchDialog::start() {
    if (!unlock::Manager::instance().unlocked() || operationActive()) return;
    if (!corecovery::journalAbsent(journalPath())) { offerResume(); return; }
    probeTools([this](bool ok) { if (ok) startPrepared(); });
}
void CoSearchDialog::startPrepared() {
    if (quitting_) return;
    const auto mode = Mode(mode_->currentData().toInt());
    std::optional<cotest::Preset> tests;
    if (!chosenTests(&tests)) return;
    const auto layout = preflight(mode);
    if (!layout) return;
    const QList<Core> cores = coresOf(*layout);
    if (cores.isEmpty()) { QMessageBox::warning(this, tr("Topology"), tr("No CPU cores detected.")); return; }
    QList<Core> skipped;
    if (mode == Mode::PerCore)
        for (const Core &c : cores) if (excluded_.contains(coreKey(c.ccd, c.slot))) skipped << c;
    if (skipped.size() == cores.size()) {
        QMessageBox::warning(this, tr("No cores to test"), tr("Every core is unticked. Tick at least one core to search.")); return;
    }
    QList<int> firsts;
    for (const Core &c : cores) if (!skipped.contains(c)) firsts << starts_.value(coreKey(c.ccd, c.slot), DEFAULT_START);
    const int minutes = Search::estimateMinutes(mode, levelFrom(level_->currentData().toString()).value_or(Level::Fast),
                                                int(firsts.size()), limit_->value(), tuning(), firsts, tests) + ownTestMinutes();
    if (QMessageBox::warning(this, tr("Risk of a system crash"),
            tr("Undervolting may freeze or reboot the system. No applications can be protected against a hard lockup. "
               "The assistant resets the CPU curve when it can, but it cannot restore unsaved offsets. "
               "CO Search has no custom temperature cutoff; the CPU's own firmware thermal management remains active. "
               "This search takes roughly %1 h %2 min. Continue?").arg(minutes / 60).arg(minutes % 60),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    saveSettings();
    if (!ryzen::confirmExtreme(this, limit_->value())) return;
    search_.emplace(mode, levelFrom(level_->currentData().toString()).value_or(Level::Fast), limit_->value(), cores, tuning());
    search_->setVerification(tests);
    if (!applyCrashGuards(*search_)) {
        search_.reset();
        QMessageBox::critical(this, tr("CO crash guard corrupted"),
            tr("The recorded unsafe CO offsets cannot be read. Search is blocked rather than retrying a known crash value."));
        return;
    }
    for (const Core &c : skipped) search_->exclude(c.ccd, c.slot);
    if (mode == Mode::PerCore) {
        QStringList starts;
        for (const Core &c : cores) {
            if (skipped.contains(c)) continue;
            const int v = starts_.value(coreKey(c.ccd, c.slot), DEFAULT_START);
            search_->setStart(c.ccd, c.slot, v);
            starts << QStringLiteral("CCD%1/%2 %3").arg(c.ccd).arg(c.slot).arg(v);
            if (v < limit_->value())
                note(tr("CCD%1 / %2: Start %3 is past the limit; it starts at %4.").arg(c.ccd).arg(c.slot).arg(v).arg(limit_->value()));
        }
        const QString preset = preset_->currentData().toString();
        note(preset.isEmpty() ? tr("Starts (typed): %1").arg(starts.join(", "))
                              : tr("Starts (preset '%1'): %2").arg(preset, starts.join(", ")));
    }
    for (int i = 0; i < search_->cores().size(); ++i) {
        const Core &c = search_->cores()[i];
        const Search::CoreState st = search_->coreState(i);
        if (st.excluded) note(tr("CCD%1 / %2 excluded: stays at stock.").arg(c.ccd).arg(c.slot));
        else if (st.failed) note(tr("Crash guard: CCD%1 / %2 is never tested at %3 or below.").arg(c.ccd).arg(c.slot).arg(*st.failed), theme::WARN);
    }
    if (const auto all = readAllCoreGuard(); mode == Mode::AllCore && all && !all->isEmpty())
        note(tr("Crash guard: all-core is never tested at %1 or below.").arg(all->value("failed").toInt()), theme::WARN);
    QStringList otherBios;
    for (const QJsonValue &v : readCrashGuards().value_or(QJsonArray{})) {
        const QString b = v.toObject().value("bios").toString();
        if (!b.isEmpty() && b != biosVersion())
            otherBios << QStringLiteral("CCD%1/%2 (%3)").arg(v.toObject().value("ccd").toInt()).arg(v.toObject().value("slot").toInt()).arg(b);
    }
    if (!otherBios.isEmpty())
        note(tr("Crash guards recorded under another BIOS (now %1): %2. They still apply; Crash guards… can remove them.")
                 .arg(biosVersion(), otherBios.join(", ")), theme::WARN);
    verifiedProfile_.clear();
    peakMhz_.clear();
    hardReboots_ = 0;
    attempts_ = {};
    trialEvidence_ = {};
    trialNo_ = 0;
    journalSnapshot_.reset();
    launch();
}

void CoSearchDialog::verifyProfile() {
    if (!unlock::Manager::instance().unlocked() || operationActive()) return;
    if (!corecovery::journalAbsent(journalPath())) { offerResume(); return; }
    probeTools([this](bool ok) { if (ok) verifyPrepared(); });
}
void CoSearchDialog::verifyPrepared() {
    if (quitting_) return;
    std::optional<cotest::Preset> tests;
    if (!chosenTests(&tests)) return;
    QStringList profiles;
    for (const QString &f : QDir(ryzen::profilesDir()).entryList({"*.json"}, QDir::Files, QDir::Name)) profiles << f.chopped(5);
    if (profiles.isEmpty()) { QMessageBox::information(this, tr("Verify a profile"), tr("No saved Ryzen Curve profiles.")); return; }
    bool ok = false;
    const QString pick = QInputDialog::getItem(this, tr("Verify a profile"), tr("Profile to verify:"), profiles,
                                               std::max<int>(0, profiles.indexOf(preset_->currentData().toString())), false, &ok);
    if (!ok || pick.isEmpty()) return;
    // Same file format as Ryzen Curve → Save Profile (and applyPreset).
    QFile f(ryzen::profilesDir() + '/' + pick + ".json");
    const QJsonDocument doc = f.open(QIODevice::ReadOnly) && f.size() <= 256 * 1024 ? QJsonDocument::fromJson(f.readAll()) : QJsonDocument();
    if (!doc.isObject()) { QMessageBox::warning(this, tr("Verify a profile"), tr("Profile '%1' could not be read.").arg(pick)); return; }
    const QJsonObject d = doc.object();
    QHash<int, int> values;
    bool anyPer = false;
    QStringList outside;  // verified as stored or not at all: a clamped value would be verified under the profile's name
    for (const QJsonValue &v : d.value("cores").toArray()) {
        const QJsonObject c = v.toObject();
        if (c.value("ccx").toInt() != 0) continue;
        const int key = coreKey(c.value("ccd").toInt(), c.contains("slot") ? c.value("slot").toInt() : c.value("core").toInt());
        if (c.value("disabled").toBool()) { values.insert(key, 0); anyPer = true; }
        else if (c.value("coper").isDouble()) {
            const int x = c.value("coper").toInt();
            if (x < -50 || x > 0) outside << QString::number(x);
            values.insert(key, x);
            anyPer = true;
        }
    }
    const QJsonValue coall = d.value("coall");
    if (!anyPer && !coall.isDouble()) { QMessageBox::warning(this, tr("Verify a profile"), tr("Profile '%1' has no offsets.").arg(pick)); return; }
    if (coall.isDouble() && (coall.toInt() < -50 || coall.toInt() > 0)) outside << QString::number(coall.toInt());
    if (!outside.isEmpty()) {
        QMessageBox::warning(this, tr("Verify a profile"),
            tr("Profile '%1' holds offsets outside -50…0 (%2). Only negative offsets down to -50 can be verified; "
               "the profile is not changed.").arg(pick, outside.join(", ")));
        return;
    }
    const Mode mode = anyPer ? Mode::PerCore : Mode::AllCore;
    const auto layout = preflight(mode);
    if (!layout) return;
    const QList<Core> cores = coresOf(*layout);
    if (cores.isEmpty()) { QMessageBox::warning(this, tr("Topology"), tr("No CPU cores detected.")); return; }
    const auto level = levelFrom(level_->currentData().toString()).value_or(Level::Fast);
    // Fail closed like start(): an unreadable guard file must not read as "no crash recorded".
    const auto allGuard = readAllCoreGuard();
    const auto perGuards = readCrashGuards();
    if (!perGuards || !allGuard) {
        QMessageBox::critical(this, tr("CO crash guard corrupted"),
            tr("The recorded unsafe CO offsets cannot be read. Verification is blocked rather than retrying a known crash value."));
        return;
    }
    // The test order of the cores is the Search's own; a throwaway one gives it before the limit is known.
    QList<int> v;
    int deepest = 0;
    QStringList clash, shown;
    const QHash<int, int> guards = crashGuardMap(*perGuards);
    const Search order(mode, level, limit_->value(), cores, tuning());
    for (const Core &c : order.cores()) {
        const int key = coreKey(c.ccd, c.slot);
        const int x = mode == Mode::PerCore ? values.value(key, coall.isDouble() ? coall.toInt() : 0) : coall.toInt();
        if (guards.contains(key) && x <= guards.value(key))
            clash << tr("CCD%1/%2 %3 (crashed at %4)").arg(c.ccd).arg(c.slot).arg(x).arg(guards.value(key));
        v << x;
        shown << QStringLiteral("CCD%1/%2 %3").arg(c.ccd).arg(c.slot).arg(x);
        deepest = std::min(deepest, x);
    }
    if (mode == Mode::AllCore && !allGuard->isEmpty() && coall.toInt() <= allGuard->value("failed").toInt())
        clash << tr("all-core %1 (crashed at %2)").arg(coall.toInt()).arg(allGuard->value("failed").toInt());
    if (!clash.isEmpty()) {
        QMessageBox::warning(this, tr("Verify a profile"),
            tr("These values are at or below a recorded crash on that core, so they are not applied: %1.\n\n"
               "Make them less negative, or remove the guard under Crash guards… if you no longer trust it.").arg(clash.join(", ")));
        return;
    }
    if (deepest == 0) { QMessageBox::information(this, tr("Verify a profile"), tr("Every core of '%1' is at stock: nothing to verify.").arg(pick)); return; }
    if (!ryzen::confirmExtreme(this, std::min(limit_->value(), deepest))) return;
    search_.emplace(mode, level, std::min(limit_->value(), deepest), cores, tuning());
    search_->setVerification(tests);
    const auto t = search_->startVerification(v) ? search_->inFlight() : std::nullopt;
    if (!t) { search_.reset(); QMessageBox::warning(this, tr("Verify a profile"), tr("The profile's values cannot be verified.")); return; }
    if (QMessageBox::warning(this, tr("Risk of a system crash"),
            tr("Verifying '%1' applies its offsets under load for about %2 min (longer if a core has to back off). "
               "Undervolting may freeze or reboot the system; the curve is reset to stock afterwards. Continue?")
                .arg(pick).arg((t->seconds() + 59) / 60 + ownTestMinutes())
                + (d.value("advanced").toObject().isEmpty() ? QString() : QStringLiteral("\n\n")
                    + tr("Its Curve Shaper, iGPU and PBO / DPTC settings are not applied here and not copied to the new profile.")),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) { search_.reset(); return; }
    if (readCrashGuards() != perGuards || readAllCoreGuard() != allGuard) {
        search_.reset();
        QMessageBox::warning(this, tr("Verify a profile"), tr("Recovery journal or crash guards changed during review. Reopen the preview."));
        return;
    }
    saveSettings();
    verifiedProfile_ = pick;
    peakMhz_.clear();
    note(tr("Verifying profile '%1': %2").arg(pick, shown.join(", ")), theme::INFO);
    hardReboots_ = 0;
    attempts_ = {};
    trialEvidence_ = {};
    trialNo_ = 0;
    journalSnapshot_.reset();
    launch();
}

void CoSearchDialog::manageCrashGuards() {
    if (operationActive()) return;
    if (running_) return;
    const auto guards = readCrashGuards();
    const auto all = readAllCoreGuard();
    if (!guards || !all) { QMessageBox::critical(this, tr("CO crash guard corrupted"), tr("The crash guard file cannot be read; it is left unchanged.")); return; }
    if (guards->isEmpty() && all->isEmpty()) { QMessageBox::information(this, tr("Crash Guards"), tr("No crash guards are recorded.")); return; }
    const int allRow = all->isEmpty() ? -1 : int(guards->size());  // the all-core guard, last
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("coCrashGuards"));
    dlg.setWindowTitle(tr("Crash Guards"));
    dlg.resize(560, 360);
    auto *lay = new QVBoxLayout(&dlg);
    auto *info = new QLabel(tr("Each row is a value that crashed this machine while that core was tested alone: it and every "
                               "more negative value are never tried on that core again. BIOS is the one the crash happened "
                               "under (empty: recorded before Centurion kept it); current BIOS: %1.").arg(biosVersion()));
    if (allRow >= 0)
        info->setText(info->text() + ' ' + tr("\"All cores\" is an all-core offset that crashed this machine: all-core searches "
                                              "never go to it or below."));
    info->setWordWrap(true);
    lay->addWidget(info);
    auto *table = new QTableWidget(int(guards->size()) + (allRow >= 0 ? 1 : 0), 3);
    table->setHorizontalHeaderLabels({tr("Core"), tr("Never at or below"), tr("BIOS")});
    table->horizontalHeader()->setStretchLastSection(true);
    table->verticalHeader()->hide();
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    for (int i = 0; i < guards->size(); ++i) {
        const QJsonObject g = guards->at(i).toObject();
        QStringList cpus;
        for (const QJsonValue &c : g.value("cpus").toArray()) cpus << QString::number(c.toInt());
        const QString bios = g.value("bios").toString();
        table->setItem(i, 0, new QTableWidgetItem(QStringLiteral("CCD%1 / %2  (CPU %3)").arg(g.value("ccd").toInt()).arg(g.value("slot").toInt()).arg(cpus.join(','))));
        table->setItem(i, 1, new QTableWidgetItem(QString::number(g.value("failed").toInt())));
        table->item(i, 1)->setForeground(QColor(theme::DANGER));
        table->setItem(i, 2, new QTableWidgetItem(bios));
        if (!bios.isEmpty() && bios != biosVersion()) table->item(i, 2)->setForeground(QColor(theme::WARN));
    }
    if (allRow >= 0) {
        const QString bios = all->value("bios").toString();
        table->setItem(allRow, 0, new QTableWidgetItem(tr("All cores (all-core search)")));
        table->setItem(allRow, 1, new QTableWidgetItem(QString::number(all->value("failed").toInt())));
        table->item(allRow, 1)->setForeground(QColor(theme::DANGER));
        table->setItem(allRow, 2, new QTableWidgetItem(bios));
        if (!bios.isEmpty() && bios != biosVersion()) table->item(allRow, 2)->setForeground(QColor(theme::WARN));
    }
    table->resizeColumnsToContents();
    lay->addWidget(table, 1);
    auto *box = new QDialogButtonBox(QDialogButtonBox::Close);
    QPushButton *remove = box->addButton(tr("Remove selected"), QDialogButtonBox::DestructiveRole);
    remove->setObjectName("btnDanger");
    lay->addWidget(box);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(remove, &QPushButton::clicked, &dlg, [this, &dlg, table, guards, all, allRow] {
        QSet<int> rows;
        for (const QModelIndex &i : table->selectionModel()->selectedRows()) rows.insert(i.row());
        if (rows.isEmpty()) return;
        if (QMessageBox::warning(&dlg, tr("Remove crash guards"),
                tr("Remove %1 guard(s)? A later search may then try values that crashed this machine before.").arg(rows.size()),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        if (readCrashGuards() != guards || readAllCoreGuard() != all) {
            QMessageBox::warning(&dlg, tr("Crash Guards"), tr("Recovery journal or crash guards changed during review. Reopen the preview."));
            return;
        }
        QJsonArray kept;
        QStringList gone;
        for (int i = 0; i < guards->size(); ++i) {
            if (!rows.contains(i)) { kept << guards->at(i); continue; }
            const QJsonObject g = guards->at(i).toObject();
            gone << QStringLiteral("CCD%1/%2 %3").arg(g.value("ccd").toInt()).arg(g.value("slot").toInt()).arg(g.value("failed").toInt());
        }
        if (kept.size() != guards->size()) {
            if (!corecovery::saveGuards(crashGuardPath(), kept)) {
                QMessageBox::critical(&dlg, tr("Crash Guards"), tr("Could not write the crash guard file; nothing was removed."));
                return;
            }
        }
        if (rows.contains(allRow)) {
            if (!QFile::remove(allCoreGuardPath())) {
                if (!gone.isEmpty()) note(tr("Crash guards removed: %1").arg(gone.join(", ")), theme::WARN);
                QMessageBox::critical(&dlg, tr("Crash Guards"), tr("Could not remove the all-core crash guard file."));
                return;
            }
            gone << tr("all-core %1").arg(all->value("failed").toInt());
        }
        note(tr("Crash guards removed: %1").arg(gone.join(", ")), theme::WARN);
        dlg.accept();
    });
    dlg.exec();
    refreshTable();
}

void CoSearchDialog::measureThroughput(std::function<void(const QHash<int, int> &, int)> then) {
    if (safeModeRequested_ || abort_) { then({}, -1); return; }
    if (deferMeasurement([this, then] { measureThroughput(then); })) return;
    static constexpr int PERF_SECONDS = 5;
    QStringList cpus;
    for (int i = 0; search_ && i < search_->cores().size(); ++i)
        if (search_->mode() == Mode::AllCore || !search_->coreState(i).excluded) cpus << QString::number(search_->cores()[i].cpus.first());
    if (cpus.isEmpty() || testProgram_.isEmpty()) { then({}, -1); return; }
    const QStringList args{QStringLiteral("percore"), QStringLiteral("--load"), QStringLiteral("sse"), QStringLiteral("--seconds"),
                           QString::number(PERF_SECONDS), QStringLiteral("--cpus"), cpus.join(',')};
    auto *p = new QProcess(this);
    consolelog::watch(p);
    perfTest_ = p;
    operations::notifyChanged();
    auto chunks = std::make_shared<QHash<int, int>>();
    auto buf = std::make_shared<QByteArray>();
    auto parse = [p, chunks, buf] {
        *buf += p->readAllStandardOutput();
        int nl;
        while ((nl = buf->indexOf('\n')) >= 0) {
            const QJsonObject o = QJsonDocument::fromJson(buf->left(nl)).object();
            buf->remove(0, nl + 1);
            if (o.value("ev").toString() == "core_end" && !o.value("skipped").toBool())
                chunks->insert(o.value("cpu").toInt(-1), o.value("chunks").toInt());
        }
    };
    connect(p, &QProcess::readyReadStandardOutput, this, parse);
    connect(p, &QProcess::started, this, [this, p] {
        if (pausedMeasurement_ || abort_) p->kill();
    });
    auto finish = std::make_shared<std::function<void(int)>>([this, p, chunks, then, parse](int code) {
        if (perfTest_ != p) return;
        parse();
        p->deleteLater();
        perfTest_ = nullptr;
        operations::notifyChanged();
        if (!abort_ && !safeModeRequested_ && deferMeasurement([this, then] { measureThroughput(then); })) return;
        then(*chunks, code);
    });
    connect(p, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus st) { (*finish)(st == QProcess::NormalExit ? code : -1); });
    connect(p, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) (*finish)(-1); });
    QTimer::singleShot((cpus.size() * PERF_SECONDS + 90) * 1000, p, [p] { p->kill(); });
    logLine(log_, {}, QStringLiteral("centurion-cpustress ") + args.join(' '), theme::MUTED);
    p->start(testProgram_, args);
}

void CoSearchDialog::compareThroughput(std::function<void()> then) {
    go_->setEnabled(false);
    note(tr("Measuring single-core throughput at stock, to compare with the found curve…"), theme::INFO);
    measureThroughput([this, then](const QHash<int, int> &stock, int code) {
        const QHash<int, int> curve = std::exchange(curveRun_, {});
        auto after = qScopeGuard([then] { then(); });
        if (code != 0) { note(tr("The stock throughput run did not complete; no clock-stretch comparison."), theme::WARN); return; }
        QStringList flagged;
        double lo = 0, hi = 0;
        bool any = false;
        for (int i = 0; i < search_->cores().size(); ++i) {
            const int cpu = search_->cores()[i].cpus.first();
            if (!curve.contains(cpu) || !stock.contains(cpu)) continue;
            const auto change = coinsights::changePercent(stock.value(cpu), curve.value(cpu));
            if (!change) continue;
            perf_.insert(i, *change);
            lo = any ? std::min(lo, *change) : *change;
            hi = any ? std::max(hi, *change) : *change;
            any = true;
            if (*change < coinsights::STRETCH_PERCENT)
                flagged << QStringLiteral("CCD%1/%2 %3 %").arg(search_->cores()[i].ccd).arg(search_->cores()[i].slot).arg(*change, 0, 'f', 1);
        }
        if (!any) note(tr("No throughput values to compare."), theme::WARN);
        else if (flagged.isEmpty())
            note(tr("Clock-stretch check: no single-core throughput loss against stock (%1 % … %2 %).")
                     .arg(lo, 0, 'f', 1).arg(hi, 0, 'f', 1), theme::OK);
        else
            note(tr("Clock-stretch check: lower throughput than at stock on %1. Clock stretching or a lower boost at that "
                    "offset: 1-2 points less negative there may be faster.").arg(flagged.join(", ")), theme::WARN);
        refreshTable();
    });
}

void CoSearchDialog::updateMeasurementPause() {
    if (abort_ || safeModeRequested_) return;
    // Unknown (no supply nodes, or a transient unreadable read) is not "on battery".
    const bool onAc = scenes::onAc() != std::optional<bool>(false);
    const bool profileMatches = sceneApplying_ || measurementProfile_.isEmpty()
        || pp::currentProfile(pp::primaryHandler()) == measurementProfile_;
    if (!pausedMeasurement_ && (!onAc || !profileMatches)) {
        pausedMeasurement_ = true;
        watch_->stop();
        stopTest(SIGKILL);
        if (perfTest_) perfTest_->kill();
        resume_->show();
        stop_->setEnabled(true);
        note(onAc ? tr("The power profile changed. Resume to restore the search profile and repeat the interrupted measurement.")
                  : tr("Benchmark paused. Reconnect the charger and select Resume benchmark."), theme::WARN);
    }
    if (pausedMeasurement_)
        resume_->setEnabled(onAc && !test_ && !perfTest_ && !applying_ && !sceneApplying_ && !restoringProfile_ && bool(resumeWork_));
}

bool CoSearchDialog::deferMeasurement(std::function<void()> resume) {
    updateMeasurementPause();
    if (!pausedMeasurement_) return false;
    // Kernel events and MCA counters cover the whole candidate, not just the current test.
    // A paused candidate must be tested against a fresh baseline before it can be scored.
    if (running_ && trial_) resumeWork_ = [this] { restartInterruptedTrial(); };
    else resumeWork_ = std::move(resume);
    updateMeasurementPause();
    return true;
}

void CoSearchDialog::restartInterruptedTrial() {
    if (!running_ || resetting_ || !trial_ || stopIfSuspended()) return;
    const auto generation = ++trialGeneration_;
    scanKernel([this, generation](bool ok, const QJsonArray &events, quint64 last) {
        if (!currentTrial(generation) || stopIfSuspended()) return;
        if (deferMeasurement([this] { restartInterruptedTrial(); })) return;
        if (!ok) { reset(tr("Cannot read classified kernel events; stopping without claiming a clean test.")); return; }
        for (const auto &event : events) {
            const auto e = event.toObject();
            if (e.value("kind").toString() == QLatin1String("thermal")
                && e.value("level").toString() == QLatin1String("critical")) {
                reset(tr("Critical platform emergency event: %1").arg(e.value("title").toString()));
                return;
            }
        }
        kmsgSeq_ = watchSeq_ = std::max(kmsgSeq_, last);
        mceBefore_ = mceWatch_ = mceCounters();
        evidence_ = {};
        activeCpu_ = -1;
        testIndex_ = 0;
        outcome_ = Outcome{true, {}};
        if (!writeJournal()) { reset(tr("Cannot durably save the recovery journal; no test was started.")); return; }
        runTest();
    });
}

void CoSearchDialog::resumeMeasurement() {
    if (!pausedMeasurement_ || !resume_->isEnabled() || scenes::onAc() == std::optional<bool>(false)) return;
    if (running_ && stopIfSuspended()) return;
    const auto continueWork = [this] {
        if (scenes::onAc() == std::optional<bool>(false)) { updateMeasurementPause(); return; }
        if (running_ && (scenes::gameSessions() > 0 || scenes::activeScene() != startScene_
            || ((trial_ || confirmPassed_) && CurvePage::currentCurve("cpu") != expectedCurveRecord_))) {
            reset(tr("Scene or CPU curve changed while the benchmark was paused."));
            return;
        }
        pausedMeasurement_ = false;
        resume_->hide();
        if (!running_) stop_->setEnabled(false);
        note(tr("Resuming the benchmark."), theme::INFO);
        if (auto resume = std::exchange(resumeWork_, {})) resume();
    };
    const auto handler = pp::primaryHandler();
    const auto current = pp::currentProfile(handler);
    if (measurementProfile_.isEmpty() || current == measurementProfile_) { continueWork(); return; }
    restoringProfile_ = true;
    resume_->setEnabled(false);
    QJsonObject req{{"profile", measurementProfile_}};
    if (handler) req["handler"] = handler->node;
    privileged::runUntilExit(privileged::helperPath("legion-profile-helper"), req, this,
        [this, continueWork, handler](const privileged::Result &r) {
            restoringProfile_ = false;
            if (abort_ || safeModeRequested_) { cancel(); return; }
            if (!r.ok() || pp::currentProfile(handler) != measurementProfile_) {
                note(tr("The search power profile could not be restored. The benchmark is still paused."), theme::WARN);
                updateMeasurementPause();
                return;
            }
            continueWork();
        }, 120000, {}, cpuLease_);
}

void CoSearchDialog::beginRecovery() {
    Q_ASSERT(!recoveryBusy_);
    recoveryBusy_ = true;
    operations::notifyChanged();
    recoveryCancelled_ = false;
    recoveryGoWas_ = go_->isEnabled(); recoveryVerifyWas_ = verifyBtn_->isEnabled();
    recoveryGuardsWas_ = guardsBtn_->isEnabled(); recoveryStopWas_ = stop_->isEnabled();
    go_->setEnabled(false); verifyBtn_->setEnabled(false); guardsBtn_->setEnabled(false); stop_->setEnabled(true);
}
void CoSearchDialog::endRecovery() {
    if (!recoveryBusy_) return;
    recoveryBusy_ = false;
    operations::notifyChanged();
    go_->setEnabled(recoveryGoWas_); verifyBtn_->setEnabled(recoveryVerifyWas_);
    guardsBtn_->setEnabled(recoveryGuardsWas_); stop_->setEnabled(recoveryStopWas_);
    updateResultButtons();
}

void CoSearchDialog::offerResume() {
    if (quitting_) return;
    if (operationActive() || corecovery::journalAbsent(journalPath())) return;
    recoveryCancelled_ = false;
    if (privileged::resourceActive(QStringLiteral("ryzen-co-helper"))) {
        QMessageBox::warning(this,tr("Search locked"),tr("A CPU curve helper is still running. Wait for it to exit before starting or resuming.")); return;
    }
    const auto reviewed = corecovery::stamp(journalPath());
    const auto snapshot = corecovery::readJournal(journalPath());
    if (!reviewed || corecovery::stamp(journalPath()) != reviewed) {
        QMessageBox::critical(this, tr("Invalid CO search journal"),
            tr("The interrupted CO Search journal cannot be read (or is larger than 1 MiB).") + "\n" + journalPath());
        return;
    }
    const auto j = snapshot ? QJsonDocument::fromJson(*snapshot).object() : QJsonObject{};
    const QString currentBoot = readBootId();
    const bool sameBoot = corecovery::sameBoot(currentBoot, j);
    auto removeJournal = [this, snapshot, reviewed]() {
        if (corecovery::remove(journalPath(), snapshot, reviewed)) return true;
        QMessageBox::critical(this, tr("Cannot remove the CO search journal"),
            tr("Recovery journal or crash guards changed during review. Reopen the preview.") + "\n" + journalPath());
        return false;
    };
    // Discarding removes the journal; in this boot only after a confirmed stock reset, so no candidate is left behind.
    auto discard = [this, sameBoot, removeJournal](std::function<void()> after) {
        if (!sameBoot) { if (removeJournal()) after(); return; }
        beginRecovery();
        note(tr("Resetting the CPU curve to stock before discarding the interrupted search…"));
        privileged::runUntilExit(privileged::helperPath("ryzen-co-helper"), QJsonObject{{"op", "reset"}}, this,
            [this, after, removeJournal](const privileged::Result &r) {
                const auto release = qScopeGuard([this]{ endRecovery(); });
                if (recoveryCancelled_) {
                    note(r.ok() ? tr("Recovery cancelled after stock reset; the journal is kept.") :
                        tr("Recovery cancelled; stock reset was not confirmed: %1. The journal is kept.").arg(r.message()), r.ok() ? theme::WARN : theme::DANGER);
                    return;
                }
                if (!r.ok()) {
                    note(tr("Reset failed: %1. The journal is kept; use Ryzen Curve → Reset, or reboot.").arg(r.message()), theme::DANGER);
                    return;
                }
                if (removeJournal()) after();
            }, 120000, [this] { note(tr("CPU helper timed out; waiting for its actual exit before continuing."), theme::WARN); });
    };
    // A journal that cannot be resumed must still be removable, or every later Start lands here again.
    auto unusable = [this, sameBoot, discard](const QString &why, bool guarded = false) {
        const auto answer = QMessageBox::warning(this, tr("Invalid CO search journal"),
            why + "\n\n" + (guarded ? tr("It cannot be safely resumed. Discard the old journal?")
                                    : tr("It cannot be safely resumed, and its interrupted value cannot be identified for a crash guard. "
                                         "Discard the old journal?")) + ' '
                + (sameBoot ? tr("The CPU curve is reset to stock first: the interrupted value may still be applied in this boot.")
                            : tr("The CPU curve is not changed: the machine has restarted since.")),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer == QMessageBox::Yes) discard([this] { note(tr("Invalid CO search journal discarded.")); });
    };
    if (!snapshot) {
        unusable(tr("The interrupted CO Search journal cannot be read (or is larger than 1 MiB).") + "\n" + journalPath());
        return;
    }
    auto s = Search::load(j.value("search").toObject());
    if (!s || j.value("version").toInt() != 3 || QUuid(j.value("boot").toString()).isNull()) {
        unusable(tr("The interrupted CO Search journal is incompatible or damaged."));
        return;
    }
    if (QUuid(currentBoot).isNull()) {
        QMessageBox::warning(this, tr("Boot identity"), tr("Cannot verify boot ID; recovery is blocked."));
        return;
    }
    if (!j.value("pending").isBool()) {
        unusable(tr("The journal has no valid pending-state marker."));
        return;
    }
    const bool pending = j.value("pending").toBool(false);
    std::optional<Trial> interrupted;
    if (pending) {
        interrupted = s->inFlight();
        if (!interrupted || trialSignature(*interrupted) != j.value("trial").toObject()) {
            unusable(tr("Saved candidate and search state disagree (journal: %1).").arg(j.value("trial").toObject().value("what").toString()));
            return;
        }
    }
    // What ended the trial in flight:
    //  - a confirmed stock reset followed quit or suspend (clean_exit): the trial runs again;
    //  - the machine restarted otherwise: a crash, recorded for good (the persistent crash guard);
    //  - the application died while the machine kept running: a failure in this search only (as a wrong
    //    result is), not a crash of the machine, so later searches are not limited by it.
    const bool cleanExit = pending && j.value("clean_exit").toBool(false);
    const bool crashed = pending && !cleanExit && !sameBoot;
    // Quarantine a crash immediately, BEFORE the user can choose Discard. Otherwise discarding the
    // journal and starting a new search would silently repeat the crash-inducing value.
    if (crashed && !saveCrashGuard(*s, *interrupted)) {
        QMessageBox::critical(this, tr("Recovery guard failed"),
            tr("Cannot save the interrupted CO candidate to the persistent crash guard. "
               "Neither resuming nor discarding the journal is safe until this is repaired."));
        return;
    }
    // The journal's cores are the topology the search ran on. After a BIOS / SMT / CCD-parking change a
    // CCD/slot may have other logical CPUs, or be gone: the stress would load the wrong CPUs and a result
    // would be credited to the wrong physical core. (The crash guard above is keyed by CCD/slot, so it holds.)
    auto topology = [](QList<Core> cores) {
        for (Core &c : cores) { c.rank = -1; std::sort(c.cpus.begin(), c.cpus.end()); }
        std::sort(cores.begin(), cores.end(), [](const Core &a, const Core &b) { return std::pair(a.ccd, a.slot) < std::pair(b.ccd, b.slot); });
        return cores;
    };
    if (topology(s->cores()) != topology(coresOf(ryzen::detect()))) {
        unusable(tr("The CPU topology changed since this search started (BIOS, SMT or a parked CCD): its cores and "
                    "logical CPUs no longer match this machine."), true);
        return;
    }
    // Crash watcher: what the system logs say about the interrupted trial (coevidence.h). It is collected
    // before the question and used only inside this search, never for the persistent crash guard.
    auto ask = [this, j, snapshot, s, interrupted, pending, cleanExit, crashed, currentBoot, discard, topology](const coevidence::Verdict &verdict) mutable {
        endRecovery();
        if (recoveryCancelled_) { note(tr("Recovery cancelled; the journal is kept."), theme::WARN); return; }
        // Repeated unexpected reboots require a new search. Preserve crash guards.
        const int rebootCount = std::clamp(j.value("reboots").toInt(),0,100000) + int(crashed);
        const QString what = pending ? interrupted->what : tr("the last resolved trial");
        // The final verification has every core undervolted: there the logs may name the culprit. A single-core
        // probe already knows its core (the guard above); evidence there is only reported.
        const bool finalStage = s->mode() == Mode::PerCore && !s->perCoreSearching();
        Outcome failed{false, {}, crashed};
        if (crashed && finalStage && verdict.kind == coevidence::Verdict::Blamed) failed.cpus = verdict.cpus;
        QString text;
        if (!pending)
            text = tr("The search stopped after its previous trial was already resolved. No candidate will be replayed.");
        else if (cleanExit)
            text = tr("%1 was interrupted. The CPU curve was reset to stock, and resuming will run this trial again.").arg(what);
        else if (crashed && finalStage)
            text = tr("The search was interrupted during %1. Undervolted cores back off by 2 points before it runs again: "
                      "only the core the system logs blame, if they blame one; otherwise every undervolted core.").arg(what);
        else if (crashed)
            text = tr("The search was interrupted while trying %1. That value is recorded as a crash: this core keeps its last "
                      "passing value, and it is never tested at that value or below again, in this or any later search.").arg(what);
        else if (finalStage)
            text = tr("The application stopped during %1 while the machine kept running. It counts as a failed verification: "
                      "every undervolted core backs off by 1 point before it runs again.").arg(what);
        else
            text = tr("The application stopped while trying %1, but the machine kept running. That value counts as failed "
                      "in this search only, as a wrong result would; no crash guard is recorded.").arg(what);
        if (pending) {
            QStringList offsets;
            if (interrupted->allCore) offsets << tr("All-core: %1").arg(*interrupted->allCore);
            else for (int i = 0; i < interrupted->perCore.size() && i < s->cores().size(); ++i) {
                if (!interrupted->perCore[i]) continue;
                const auto &c = s->cores()[i];
                offsets << QStringLiteral("CCD %1 / %2: %3").arg(c.ccd).arg(c.slot).arg(interrupted->perCore[i]);
            }
            text += "\n\n" + tr("Interrupted candidate (not the next candidate): %1").arg(offsets.join(QStringLiteral(" · ")));
        }
        // Preview follows exactly the same report/guard/replay order as the real resume.
        const auto previewGuards = readCrashGuards();
        const auto previewAllGuard = readAllCoreGuard();
        Search preview = *s;
        if (pending && !cleanExit) preview.report(failed);
        const bool previewValid = previewGuards && previewAllGuard && applyCrashGuards(preview)
            && readCrashGuards()==previewGuards && readAllCoreGuard()==previewAllGuard;
        if (previewValid) {
            auto next = pending && cleanExit ? interrupted : preview.previewNext();
            if (next && pending && cleanExit) next->reason = DecisionReason::Replay;
            if (next) {
                QStringList values;
                if (next->allCore) values << tr("All-core: %1").arg(*next->allCore);
                else for (int i = 0; i < next->perCore.size() && i < preview.cores().size(); ++i) {
                    const auto &c = preview.cores()[i];
                    values << QStringLiteral("CCD %1 / %2: %3").arg(c.ccd).arg(c.slot).arg(next->perCore[i]);
                }
                text += "\n\n" + tr("Next candidate preview: %1 (%2 s of tests, excluding overhead). %3")
                    .arg(next->what).arg(next->seconds()).arg(values.join(QStringLiteral(" · ")));
                text += QStringLiteral("\n") + decisionText(*next);
            } else text += "\n\n" + tr("No further candidate in the current search state.");
        } else text += "\n\n" + tr("Next candidate unavailable: crash guard could not be read.");
        if (crashed) text += "\n\n" + tr("System logs: %1").arg(verdict.summary);
        const auto hold=scenes::bootGuardReason();
        if (rebootCount>=2 || !hold.isEmpty()) {
            const auto reason=hold.isEmpty()?tr("Two unexpected reboots interrupted this search."):hold;
            if (QMessageBox::warning(this,tr("Search recovery paused"),
                reason+tr("\nDiscard this search and retain the crash exclusions? Cancel keeps the journal."),
                QMessageBox::Discard|QMessageBox::Cancel,QMessageBox::Cancel)==QMessageBox::Discard
                && corecovery::readJournal(journalPath())==snapshot) discard([]{});
            return;
        }
        const auto answer = QMessageBox::question(this, tr("Resume CO search"),
            text + "\n\n" + tr("Suspected reboots in this search so far: %1.").arg(rebootCount) + "\n\n"
                 + tr("Resume after resetting the CPU curve to stock? No discards this interrupted search (its values so far "
                      "stay in the table and can be saved)."),
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::No);
        if (answer != QMessageBox::Cancel) {
            if (corecovery::readJournal(journalPath()) != snapshot
                || (answer == QMessageBox::Yes && (!previewValid || readCrashGuards()!=previewGuards || readAllCoreGuard()!=previewAllGuard))) {
                QMessageBox::warning(this,tr("Resume CO search"),tr("Recovery journal or crash guards changed during review. Reopen the preview.")); return;
            }
        }
        if (answer == QMessageBox::No) {
            discard([this, s, j, pending, cleanExit, failed, rebootCount]() mutable {
                if (pending && !cleanExit) s->report(failed);
                attempts_ = j.value("attempts").toArray();
                hardReboots_ = rebootCount;
                search_ = std::move(s);
                trial_.reset();
                finished_ = false;
                refreshTable();
                updateResultButtons();
                note(tr("Interrupted search discarded. Its values so far are in the table; Save result keeps them (not verified)."));
            });
            return;
        }
        if (answer != QMessageBox::Yes || !ryzen::confirmExtreme(this, s->limit())) return;
        probeTools([this,j,snapshot,s,interrupted,pending,cleanExit,crashed,currentBoot,topology,previewGuards,previewAllGuard,failed,rebootCount,what,finalStage,verdict](bool ok) mutable {
        if (!ok) return;
        // Capability probing was asynchronous: the reviewed journal, guards,
        // boot and topology must still be the same before any recovery write.
        if (corecovery::readJournal(journalPath()) != snapshot
            || readCrashGuards()!=previewGuards || readAllCoreGuard()!=previewAllGuard || readBootId()!=currentBoot
            || topology(s->cores()) != topology(coresOf(ryzen::detect()))) {
            QMessageBox::warning(this,tr("Resume CO search"),tr("Recovery journal or crash guards changed during review. Reopen the preview.")); return;
        }
        if (scenes::gameSessions() > 0) {
            QMessageBox::warning(this, tr("Search locked"), tr("End game sessions first."));
            return;
        }
        mode_->setCurrentIndex(mode_->findData(int(s->mode())));
        level_->setCurrentIndex(level_->findData(name(s->level())));
        limit_->setValue(s->limit());
        allStart_->setValue(s->tuning().allCoreStart);
        step_->setValue(s->tuning().step); refine_->setChecked(s->tuning().refine);
        scene_->setCurrentIndex(std::max(0, scene_->findData(j.value("scene").toString())));
        attempts_ = j.value("attempts").toArray();
        peakMhz_.clear();
        const QJsonObject peaks = j.value("peaks").toObject();
        for (auto it = peaks.begin(); it != peaks.end(); ++it) peakMhz_.insert(it.key().toInt(), it.value().toInt());
        verifiedProfile_ = j.value("verify_profile").toString();
        hardReboots_ = rebootCount;
        if (pending && !cleanExit) {
            auto recoveredEvidence = selectedEvidence(*s, *interrupted, j.value("boot").toString());
            const auto oldDispatch = j.value("dispatch").toObject();
            const auto oldId = cohistory::eventId(oldDispatch);
            if (!oldId.isEmpty() && oldDispatch.value("event_boot") == j.value("boot")) {
                recoveredEvidence["event_id"] = oldId;
                recoveredEvidence["selected_ms"] = oldDispatch.value("selected_ms");
                for (const char *key : {"decision", "previous_pass", "failure_boundary"})
                    if (oldDispatch.value(key).isDouble()) recoveredEvidence[key] = oldDispatch.value(key);
            }
            s->report(failed);
            QJsonObject recovered{{"t", double(QDateTime::currentSecsSinceEpoch())},
                {"what", interrupted->what}, {"pass", false},
                {"note", crashed ? "reboot; unsafe candidate quarantined" : "application stopped; failed in this search only"},
                {"logs", crashed ? verdict.summary : QString()}};
            if (s->mode() == Mode::PerCore && !finalStage) {
                for (int i = 0; i < interrupted->perCore.size(); ++i) {
                    if (interrupted->perCore[i] == 0) continue;
                    recovered["core"] = i;
                    recovered["value"] = interrupted->perCore[i];
                    break;
                }
            }
            for (auto it = recoveredEvidence.constBegin(); it != recoveredEvidence.constEnd(); ++it) recovered[it.key()] = it.value();
            recovered["observed_result"] = QStringLiteral("interrupted");
            recovered["resolved_ms"] = QDateTime::currentMSecsSinceEpoch();
            recovered["resolved_boot"] = currentBoot;
            attempts_.append(recovered);
        }
        if (!applyCrashGuards(*s)) {
            QMessageBox::critical(this, tr("CO crash guard corrupted"),
                tr("Recorded crash exclusions cannot be read. No CO value was written."));
            return;
        }
        search_ = std::move(s);
        trial_.reset();
        bootId_ = currentBoot;
        journalSnapshot_ = snapshot;
        priorScene_ = j.value("prior_scene").toString();
        // A preset deleted since is still what this search runs: show it, not the one chosen for the next search.
        const QString tests = search_->verification() ? search_->verification()->name : QString();
        if (testPreset_->findData(tests) < 0) testPreset_->addItem(tests, tests);
        testPreset_->setCurrentIndex(testPreset_->findData(tests));
        scenes::Before before;
        if (const auto o = j.value("before").toObject(); !o.isEmpty()) {
            before.known = true;
            before.platformProfile = o.value("platform_profile").toString();
            const QString preset = o.value("tuning").toString();
            before.tuning = {preset.isEmpty() ? scenes::Choice::Reset : scenes::Choice::Profile, preset};
        }
        // Commit the RECOVERED state before any further SMU write; another abrupt reboot may now
        // safely resume from a state where the failed candidate is already excluded. A trial to run again
        // needs no new state: the journal on disk already holds it, pending.
        if (!cleanExit && !writeJournal()) {
            QMessageBox::critical(this, tr("Recovery journal failed"),
                tr("Cannot durably commit the recovered state. No CO value was applied."));
            search_.reset();
            return;
        }
        trialNo_ = attempts_.size();
        note(!pending ? tr("Recovery: continuing after last resolved trial. Resetting to stock first.")
             : cleanExit ? tr("Recovery: %1 runs again. Resetting to stock first.").arg(what)
             : crashed ? tr("Recovery: %1 marked unsafe and excluded. Resetting to stock first.").arg(what)
                       : tr("Recovery: %1 counted as failed in this search. Resetting to stock first.").arg(what));
        if (crashed) note(tr("System logs: %1").arg(verdict.summary));
        const std::optional<Trial> again = cleanExit ? interrupted : std::nullopt;
        beginRecovery();
        privileged::runUntilExit(privileged::helperPath("ryzen-co-helper"), QJsonObject{{"op", "reset"}}, this,
            [this, again, before, sameBoot = j.value("boot").toString() == currentBoot](const privileged::Result &r) {
                endRecovery();
                if (!r.ok()) { note(tr("Reset failed: %1. Not resuming.").arg(r.message()), theme::DANGER); search_.reset(); return; }
                if (recoveryCancelled_) {
                    search_.reset(); replay_.reset();
                    note(tr("Recovery cancelled after stock reset; the journal is kept."), theme::WARN); return;
                }
                const QString keep = priorScene_;
                replay_ = again;
                launch();
                priorScene_ = keep;
                if (before.known) {
                    // After a reboot the optimizations are those of this boot; the firmware may have kept the search's power profile.
                    if (sameBoot || !before_.known) before_ = before;
                    else before_.platformProfile = before.platformProfile;
                }
            }, 120000, [this] { note(tr("CPU helper timed out; waiting for its actual exit before continuing."), theme::WARN); });
        });
    };
    if (crashed) {
        beginRecovery();
        note(tr("Reading the system logs of the crashed boot…"));
        gatherEvidence(j, *s, *interrupted, ask);
    } else {
        ask({});
    }
}

void CoSearchDialog::gatherEvidence(const QJsonObject &journal, const Search &search, const Trial &trial,
                                    std::function<void(const coevidence::Verdict &)> then) {
    using coevidence::Record;
    // 1. What the live watcher saw during the trial and committed to the journal before the crash.
    QList<Record> records;
    for (const QJsonValue &v : journal.value("evidence").toArray())
        if (const auto r = Record::fromJson(v.toObject())) records << *r;
    const QString crashed = journal.value("boot").toString();
    QList<int> offsets = trial.perCore;
    if (trial.allCore) offsets = QList<int>(search.cores().size(), *trial.allCore);
    const QList<Core> cores = search.cores();
    privileged::run(privileged::helperPath("health-reader"), QJsonObject{{"op", "boots"}}, this,
        [this, records, crashed, offsets, cores, then](const privileged::Result &b) mutable {
            if (recoveryCancelled_) { then({}); return; } // no new evidence request after Cancel
            // 3. pstore records the boot history attributes to the crashed boot (a kernel panic's last lines).
            bool previousIsCrashed = false;
            if (b.ok()) {
                const QJsonArray boots = b.json.value("boots").toArray();  // newest first
                const QString current = b.json.value("current").toString();
                for (int i = 0; i + 1 < boots.size(); ++i)
                    if (boots[i].toObject().value("boot").toString() == current)
                        previousIsCrashed = boots[i + 1].toObject().value("boot").toString() == crashed;
                for (const QJsonValue &e : b.json.value("pstore").toObject().value("entries").toArray()) {
                    if (e.toObject().value("boot").toString() != crashed) continue;
                    for (const QString &line : e.toObject().value("text").toString().split('\n'))
                        if (const auto r = coevidence::fromKernelText(line, QStringLiteral("pstore"))) records << *r;
                }
            }
            privileged::run(privileged::helperPath("health-reader"), QJsonObject{{"since", 0.0}}, this,
                [records, previousIsCrashed, offsets, cores, then](const privileged::Result &k) mutable {
                    // 2. Machine checks the kernel found in the banks early in THIS boot: left there by the reset,
                    // so they belong to the boot before - used only when that is surely the crashed one.
                    if (k.ok() && previousIsCrashed) {
                        for (const QJsonValue &v : k.json.value("events").toArray()) {
                            const QJsonObject e = v.toObject();
                            if (e.value("kind").toString() != "mce" || e.value("ts_us").toDouble() > 120e6) continue;
                            if (const auto r = coevidence::fromEvent(e, QStringLiteral("boot-kernel")))
                                records << *r;
                        }
                    }
                    coevidence::Verdict v = coevidence::judge(records, cores, offsets);
                    if (!previousIsCrashed)
                        v.summary += ' ' + tr("(Machine checks from this boot's start were not used: the boot history cannot confirm "
                                              "that the previous boot is the one that crashed.)");
                    then(v);
                }, 30000);
        }, 30000);
}

void CoSearchDialog::launch() {
    if (quitting_) return;
    // Confirmation and recovery reset may have taken time. Recheck the
    // recorded stock state, AC and game ownership before starting a trial.
    if (!acAvailable()) { replay_.reset(); return; }
    if (privileged::resourceActive(QStringLiteral("ryzen-co-helper")) || scenes::gameSessions() > 0 || CurvePage::currentState("cpu") != "stock") {
        replay_.reset();
        QMessageBox::warning(this,tr("Search locked"),tr("CPU curve or game tuning ownership changed before launch. No trial was started.")); return;
    }
    auto *ownerWindow = parentWidget() ? qobject_cast<MainWindow *>(parentWidget()->window()) : nullptr;
    if (ownerWindow && ownerWindow->coSearchConflictingOperation()) {
        replay_.reset();
        QMessageBox::warning(this, tr("Search locked"), tr("Wait for active tuning, CPU tests, cooling tests, firmware updates and backups to finish before starting CO Search.")); return;
    }
    bootId_ = readBootId();
    if (QUuid(bootId_).isNull()) { replay_.reset(); QMessageBox::warning(this, tr("Boot identity"), tr("Cannot verify boot ID.")); return; }
    auto inhibit = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.login1"), QStringLiteral("/org/freedesktop/login1"),
        QStringLiteral("org.freedesktop.login1.Manager"), QStringLiteral("Inhibit"));
    inhibit << QStringLiteral("sleep:handle-lid-switch") << QStringLiteral("Centurion")
            << tr("CO Search is measuring CPU stability") << QStringLiteral("block");
    const QDBusReply<QDBusUnixFileDescriptor> inhibitor = QDBusConnection::systemBus().call(inhibit, QDBus::Block, 2500);
    if (!inhibitor.isValid() || !inhibitor.value().isValid()) {
        replay_.reset();
        QMessageBox::warning(this, tr("Search locked"), tr("The system sleep inhibitor could not be acquired. CO Search was not started."));
        return;
    }
    cpuLease_ = privileged::acquireCoSearchLease(this);
    if (!cpuLease_) {
        replay_.reset();
        QMessageBox::warning(this, tr("Search locked"), tr("A conflicting operation is active. No CO Search trial was started."));
        return;
    }
    sleepInhibitor_ = inhibitor.value();
    ++trialGeneration_;
    running_ = true;
    abort_ = false;
    finished_ = false;
    safeModeRequested_ = false;
    measurementProfile_.clear();
    operations::notifyChanged();
    cleanExit_ = false;
    suspendInterrupted_ = false;
    suspendBaselineNs_ = sysinfo::suspendOffsetNs();
    for (QWidget *w : std::initializer_list<QWidget *>{go_, mode_, level_, limit_, scene_, testPreset_, verifyBtn_, guardsBtn_}) w->setEnabled(false);
    stop_->setEnabled(true);
    confirmPassed_ = false;
    curveRun_.clear();
    perf_.clear();
    searchElapsed_.start(); testElapsed_.invalidate();
    measuredOverheadMs_ = 0; measuredTests_ = 0;
    passForecast_.reset(); failForecast_.reset();
    updateEstimate();
    refreshTable();
    updateResultButtons();
    priorScene_ = scenes::activeScene();
    if (scenes::builtin(priorScene_)) priorScene_.clear();  // left behind by a search that could not put things back
    // Checked before anything changes: how far the scene active now can be put back after the search.
    if (!priorScene_.isEmpty() && scene_->currentData().toString() != priorScene_) {
        const auto draft = scenes::load(priorScene_);
        const auto prior = draft ? scenes::resolve(*draft) : std::nullopt;
        if (!prior)
            note(tr("The current scene '%1' cannot be loaded: it will not be applied again after the search.").arg(priorScene_), theme::WARN);
        else if (!scenes::trackable(*prior))
            note(tr("The current scene '%1' uses Scene Studio features: after the search only its hardware settings are applied "
                    "again. Apply it once more to resume its Studio actions and automation.").arg(priorScene_), theme::WARN);
    }
    before_ = {};
    if (const QString chosen = scene_->currentData().toString(); scenes::builtin(chosen)) {
        before_ = scenes::captureBefore();
        const auto draft = scenes::load(priorScene_);
        const auto prior = draft ? scenes::resolve(*draft) : std::nullopt;
        if (before_.unnamedTuning && (!prior || prior->tuning.kind == scenes::Choice::Unchanged))
            note(tr("Optimizations are in effect that belong to no approved preset: after the search they go back to their original values."), theme::WARN);
        if (before_.platformProfile == QLatin1String("custom") && (!prior || prior->firmware.isEmpty()))
            note(tr("The Custom power profile comes back after the search. Check its limits then: the firmware may not keep values that no scene holds."), theme::WARN);
    }
    if (search_->verification())
        note(tr("Verification tests: %1 (%2)").arg(search_->verification()->name,
             cotest::duration(cotest::seconds(*search_->verification(), int(search_->cores().size())))), theme::INFO);
    guard_->start();
    const auto generation = trialGeneration_;
    cleanTime_.invalidate();
    cleanRounds_=0;
    initialStock_ = QJsonObject();
    auto begin = [this, generation] {
        if (generation != trialGeneration_ || !running_ || resetting_) return;
        if (stopIfSuspended()) return;
        if (abort_ || scenes::gameSessions() > 0) {
            reset(tr("Search cancelled before the first trial")); return;
        }
        startScene_ = scenes::activeScene();
        measurementProfile_ = pp::currentProfile(pp::primaryHandler()).value_or(QString());
        note(tr("%1 search, %2 level, limit %3. Every tested candidate will be cleared afterward.")
                 .arg(search_->mode() == Mode::AllCore ? tr("All-core") : tr("Per-core"), name(search_->level())).arg(search_->limit()));
        if (search_->tuning().refine)
            note(tr("After a coarse failure, test untried offsets one point at a time inside the passing interval."));
        else if (search_->mode() == Mode::PerCore)
            note(tr("Per-core: step %1. A core's first failure after a pass ends it at its last passing value; a failed "
                    "Start climbs back by the step. You can change the step during the run.").arg(search_->tuning().step));
        // Baseline: only kernel events logged after this point count against a trial.
        kmsgSeq_ = 0;
        scanKernel([this, generation](bool ok, const QJsonArray &, quint64 last) {
            if (generation != trialGeneration_ || !running_ || resetting_) return;
            if (!ok) { reset(tr("Cannot read classified kernel events; not starting.")); return; }
            kmsgSeq_ = last;
            if (mceCounters().isEmpty())
                note(tr("MCA threshold counters are not readable here: corrected errors count only once the kernel logs them "
                        "(its MCE poll can take up to 5 minutes), so a pass is weaker evidence."));
            if (!continuous_->isChecked()) { step(); return; }
            note(tr("Measuring per-core stock throughput before continuous verification…"));
            measureThroughput([this,generation](const QHash<int,int> &chunks,int code) {
                if (generation!=trialGeneration_ || !running_ || resetting_) return;
                if (abort_ || code || chunks.isEmpty()) {reset(tr("Stock baseline incomplete"));return;}
                for (auto it=chunks.cbegin();it!=chunks.cend();++it)
                    initialStock_.insert(QString::number(it.key()),it.value());
                step();
            });
        });
    };
    const QString scene = scene_->currentData().toString();
    auto *win = parentWidget() ? qobject_cast<MainWindow *>(parentWidget()->window()) : nullptr;
    if (scene.isEmpty() || scene == priorScene_) { begin(); return; }
    if (!win || !win->scenes()) { reset(tr("Scenes are not available here; choose \"keep the current settings\".")); return; }
    sceneApplying_ = true;
    note(tr("Applying the CO search scene '%1'…").arg(scene));
    if (!win->scenes()->applyTracked(scene, cpuLease_, [this, scene, begin, generation](const QString &outcome, bool ok) {
        if (generation != trialGeneration_) return;
        sceneApplying_ = false;
        if (!running_ || resetting_) return;
        if (!ok || scenes::activeScene() != scene || outcome == QLatin1String("interrupted")) {
            reset(tr("The CO search scene failed to apply: %1").arg(scenes::outcomeLabel(outcome))); return;
        }
        if (abort_) { reset(tr("Cancelled")); return; }
        begin();
    }, false)) {
        sceneApplying_ = false;
        reset(tr("The CO search scene failed to apply: %1").arg(scene));
    }
}

void CoSearchDialog::step() {
    if (!running_ || resetting_ || stopIfSuspended()) return;
    if (abort_) { reset(tr("Cancelled")); return; }
    if (deferMeasurement([this] { step(); })) return;
    // After a clean exit the trial that was cut short runs again; the snapshot is from after its next().
    const bool replaying = replay_.has_value();
    trial_ = replay_ ? std::exchange(replay_, std::nullopt) : search_->next();
    if (replaying && trial_) trial_->reason = DecisionReason::Replay;
    applyTuning_->setEnabled(trial_.has_value() && search_->perCoreSearching());
    refreshTable();
    if (!trial_) {
        finished_ = true;
        // The final verification's curve is still applied (its journal stays pending): measure throughput with it now,
        // the stock run follows the reset (compareThroughput), so both run on an equally warm CPU.
        if (!confirmPassed_) { reset(tr("Search finished")); return; }
        note(tr("Measuring single-core throughput with the found curve (clock-stretch check)…"), theme::INFO);
        measureThroughput([this](const QHash<int, int> &chunks, int code) {
            if (stopIfSuspended()) { reset(tr("Search interrupted by system suspend.")); return; }
            if (abort_) { reset(tr("Cancelled")); return; }
            if (code == 1) {
                finished_ = false;  // a wrong result with the found curve: not verified
                note(tr("Wrong result during the throughput run with the found curve: it is NOT stable and is not saved as verified."), theme::DANGER);
            }
            curveRun_ = code == 0 ? chunks : QHash<int, int>{};
            reset(tr("Search finished"));
        });
        return;
    }
    trialSignature_ = trialSignature(*trial_);  // a resume compares it with what the search itself would run
    if (search_->confirming())
        if (const auto own = ownTest(ownCommand_->text(), ownMinutes_->value())) trial_->tests << *own;
    if (continuous_->isChecked() && search_->confirming()) {
        if (initialStock_.isEmpty()) { reset(tr("Restart with continuous verification enabled to record stock throughput.")); return; }
        trial_->tests.prepend(Test{{QStringLiteral("physical"),QStringLiteral("--load"),QStringLiteral("sse"),
                                    QStringLiteral("--seconds"),QStringLiteral("15")},15});
        if (!cleanTime_.isValid()) cleanTime_.start();
    }
    ++trialGeneration_;
    ++trialNo_;
    testElapsed_.invalidate();
    updateForecast();
    evidence_ = {};
    activeCpu_ = -1;
    trialEvidence_ = selectedEvidence(*search_, *trial_, bootId_);
    trialEvidence_["event_id"] = QUuid::createUuid().toString(QUuid::WithoutBraces);
    trialEvidence_["selected_ms"] = QDateTime::currentMSecsSinceEpoch();
    if (!writeJournal()) { reset(tr("Cannot durably save the recovery journal; no CO offset was written.")); return; }
    // INTENTIONAL: CO Search writes trial offsets on its own schedule while the rest of
    // Centurion stays usable (protected session, d174155). The live curve during a search
    // is the trial value below, not a saved profile. This is by design, not a stability bug.
    const bool all = trial_->allCore.has_value();
    QJsonObject req;
    if (all) {
        req = {{"op", "set_coall"}, {"params", QJsonObject{{"value", *trial_->allCore}}}};
        expectedCurve_ = *trial_->allCore == 0 ? QStringLiteral("stock") : QStringLiteral("all-core %1").arg(*trial_->allCore);
    } else {
        QJsonArray entries;
        for (int i = 0; i < search_->cores().size(); ++i) {
            const Core &c = search_->cores()[i];
            entries.append(QJsonObject{{"ccd", c.ccd}, {"ccx", 0}, {"core", c.slot}, {"coper", trial_->perCore[i]}});
        }
        req = {{"op", "set_coper_batch"}, {"params", QJsonObject{{"entries", entries}}}};
        expectedCurve_ = QStringLiteral("per-core");
    }
    if (search_->limit() < ryzen::ExtremeThreshold) {
        auto params = req.value("params").toObject();
        params["allow_extreme"] = true;
        req["params"] = params;
    }
    note(tr("Trial %1: %2 (about %3 s plus setup). %4").arg(trialNo_).arg(trial_->what).arg(trial_->seconds()).arg(search_->stageText()), theme::INFO);
    note(decisionText(*trial_), theme::INFO);
    mceBefore_ = mceCounters();
    applying_ = true;
    privileged::runUntilExit(privileged::helperPath("ryzen-co-helper"), req, this, [this](const privileged::Result &r) {
        applying_ = false;
        if (!running_) return;
        if (stopIfSuspended()) { reset(tr("Search interrupted by system suspend.")); return; }
        if (!r.ok()) { reset(tr("SMU write rejected: %1").arg(r.message())); return; }
        if (abort_) { reset(tr("Cancelled after in-flight write")); return; }
        expectedCurveRecord_ = CurvePage::currentCurve("cpu");
        if (expectedCurveRecord_.value("state").toString() != expectedCurve_) {
            reset(tr("The CPU curve journal does not match the benchmark candidate."));
            return;
        }
        watchSeq_ = kmsgSeq_;
        mceWatch_ = mceBefore_;
        watch_->start();
        testIndex_ = 0;
        outcome_ = Outcome{true, {}};
        runTest();
    }, 120000, [this] { note(tr("CPU helper timed out; waiting for its actual exit before continuing."), theme::WARN); }, cpuLease_);
}

void CoSearchDialog::runTest() {
    if (deferMeasurement([this] { runTest(); })) return;
    if (!watch_->isActive()) watch_->start();
    const Test &t = trial_->tests[testIndex_];
    test_ = new QProcess(this);
    consolelog::watch(test_);
    testBuf_.clear();
    testEnd_ = {};
    testStartEv_ = {};
    lastPhaseEv_ = {};
    if (testIndex_ == 0) firstFailure_ = {};
    testStart_ = QDateTime::currentSecsSinceEpoch();
    testElapsed_.start();
    // The safety deadline counts suspended time as before, independently of wall clock changes.
    testDeadlineBootMs_ = sysinfo::presentationClock().count() + (qint64(t.seconds) + 120) * 1000;
    logLine(log_, {}, (t.own ? QString() : QStringLiteral("centurion-cpustress ")) + t.args.join(' '), theme::MUTED);
    const auto generation = trialGeneration_;
    const QPointer<QProcess> process(test_);
    auto current = [this, process, generation] { return process && test_ == process.data() && currentTrial(generation); };
    connect(test_, &QProcess::started, this, [this, current] {
        if (!current()) return;
        ownGroup_ = trial_->tests[testIndex_].own ? test_->processId() : 0;
        if (pausedMeasurement_ || abort_) stopTest(SIGKILL);
    });
    connect(test_, &QProcess::readyReadStandardOutput, this, [this, current] { if (current()) testOutput(); });
    connect(test_, &QProcess::finished, this, [this, current](int code, QProcess::ExitStatus status) {
        if (current()) testFinished(code, status != QProcess::NormalExit);
    });
    connect(test_, &QProcess::errorOccurred, this, [this, current](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart && current()) {
            test_->deleteLater(); test_ = nullptr;
            note(tr("CPU test failed to start."), theme::DANGER); cancel();
        }
    });
    if (!t.own) { test_->start(testProgram_, t.args); return; }
    ownTimeUp_ = ownError_ = false;
    status_->setText(tr("Trial %1: your own test, %2 min").arg(trialNo_).arg(t.seconds / 60));
    test_->setProcessChannelMode(QProcess::MergedChannels);
    test_->setStandardInputFile(QProcess::nullDevice());
    // Its own process group, so its children end with it. `timeout` is told when this process dies and ends
    // the group; its own limit is only a backstop behind the timer below.
    test_->setChildProcessModifier([] { ::setsid(); ::prctl(PR_SET_PDEATHSIG, SIGTERM); });
    QTimer::singleShot(t.seconds * 1000, test_, [this, current] {
        if (!current()) return;
        ownTimeUp_ = true;
        stopTest(SIGTERM);
        QTimer::singleShot(5000, test_, [this, current] { if (current()) stopTest(SIGKILL); });
    });
    test_->start(QStringLiteral("timeout"),
                 QStringList{QStringLiteral("--kill-after=5"), QString::number(t.seconds + 30)} + t.args);
}

void CoSearchDialog::stopTest(int signal) {
    if (!test_ || test_->state() == QProcess::NotRunning) return;
    if (ownGroup_ > 0) ::kill(-pid_t(ownGroup_), signal);
    else if (signal == SIGKILL) test_->kill();
    else test_->terminate();
}

void CoSearchDialog::testOutput() {
    testBuf_ += test_->readAllStandardOutput();
    if (trial_->tests[testIndex_].own) {
        if (!ownError_ && ownErrorIn(testBuf_)) {
            ownError_ = true;
            note(tr("Your own test reported a wrong result."), theme::DANGER);
            stopTest(SIGKILL);
        }
        testBuf_ = testBuf_.right(64);  // enough to find a message split between two reads
        return;
    }
    int nl;
    while ((nl = testBuf_.indexOf('\n')) >= 0) {
        const QJsonObject o = QJsonDocument::fromJson(testBuf_.left(nl)).object();
        testBuf_.remove(0, nl + 1);
        const QString ev = o.value("ev").toString();
        if (ev == "end") testEnd_ = o;
        else if (ev == "start") testStartEv_ = o;
        else if (ev == "core" && o.value("cpu").toInt(-1) != activeCpu_) {
            // Single-core parts: which core carries the load now, kept in the journal for a crash.
            activeCpu_ = o.value("cpu").toInt(-1);
            writeJournal();
        }
        else if (ev == "error") {
            if (firstFailure_.isEmpty()) {
                // Kept with the attempt so the first failure can be reproduced: core, CO value, kernel, seed, idle wait.
                QList<QList<int>> coreCpus;
                for (const auto &c : search_->cores()) coreCpus << c.cpus;
                firstFailure_ = cofirstfailure::build(testStartEv_, o, lastPhaseEv_, coreCpus, trial_->perCore,
                                                      trial_->allCore.value_or(0), trial_->tests[testIndex_].args);
                logLine(log_, {}, tr("          first wrong result: %1").arg(cofirstfailure::describe(firstFailure_)), theme::DANGER);
            } else {
                logLine(log_, {}, tr("          wrong result on CPU %1").arg(o.value("cpu").toInt()).trimmed(), theme::DANGER);
            }
        }
        else if (ev == "phase" && !pausedMeasurement_) {
            lastPhaseEv_ = o;
            const QJsonValue mhz = o.value("mhz_max");
            if (mhz.isDouble() && search_->perCoreSearching())  // a single core under test: its peak boost
                for (int i = 0; i < trial_->perCore.size(); ++i)
                    if (trial_->perCore[i] != 0) peakMhz_[i] = std::max(peakMhz_.value(i), mhz.toInt());
            status_->setText(tr("Trial %1: %2 · test %3/%4 · cycle %5 · %6 · %7%8")
                .arg(trialNo_).arg(trial_->what).arg(testIndex_ + 1).arg(trial_->tests.size()).arg(o.value("cycle").toInt() + 1)
                .arg(o.value("kernel").toString(), o.value("phase").toString(),
                     mhz.isDouble() ? QStringLiteral(" · up to %1 MHz").arg(mhz.toInt()) : QString()));
        }
    }
}

void CoSearchDialog::testFinished(int code, bool crashed) {
    if (!test_) return;
    qint64 measured = testElapsed_.isValid() ? testElapsed_.elapsed() : -1;
    testElapsed_.invalidate();
    testOutput();                                            // what is left in the pipe
    if (!testBuf_.isEmpty()) { testBuf_ += '\n'; testOutput(); }  // a last line without its newline
    test_->deleteLater();
    test_ = nullptr;
    // What the user's program left behind would load the next test.
    const qint64 group = std::exchange(ownGroup_, 0);
    const bool leftRunning = group > 0 && ::kill(-pid_t(group), SIGKILL) == 0;
    if (stopIfSuspended()) { reset(tr("Search interrupted by system suspend.")); return; }
    if (abort_) { reset(tr("Cancelled while testing")); return; }
    if (deferMeasurement([this] { runTest(); })) return;
    if (trial_->tests[testIndex_].own) {
        const OwnResult own = judgeOwn(ownTimeUp_, measured, code, crashed, ownError_, leftRunning);
        if (own == OwnResult::Invalid) {
            reset(tr("Your own test ended after %1 s with code %2 without testing: check the command.").arg(measured / 1000).arg(code));
            return;
        }
        testEnd_ = {{"status", own == OwnResult::Pass ? "pass" : "fail"}};  // no core is named: all of them back off
        code = own == OwnResult::Pass ? 0 : 1;
        crashed = false;
        measured = -1;  // says nothing about the overhead of the other tests
    }
    const QString status = testEnd_.value("status").toString();
    if (crashed) {
        // A stress process that dies by a signal on an undervolted core is a failure of that offset.
        outcome_ = Outcome{false, {}, true};
        note(tr("CPU test crashed (exit status %1). Applying additional CO safety margin.").arg(code), theme::DANGER);
    } else if (status == "fail" && code == 1) {
        QList<int> cpus;
        for (const auto &v : testEnd_.value("failed").toArray()) cpus << v.toInt();
        outcome_ = Outcome{false, cpus};
    } else if (status != "pass" || code != 0) {
        reset(tr("CPU test did not complete (%1): %2").arg(status.isEmpty() ? QString::number(code) : status, testEnd_.value("msg").toString()));
        return;
    } else {
        // Record overhead from completed successful tests only, never from a
        // crash, failed calculation or a truncated run.
        if (measured >= 0) {
            const qint64 expected = qint64(trial_->tests[testIndex_].seconds) * 1000;
            measuredOverheadMs_ += std::max(qint64(0), measured - expected);
            ++measuredTests_;
        }
        if (++testIndex_ < trial_->tests.size()) {
            if (!continuous_->isChecked() || !search_->confirming()) { runTest(); return; }
            QTimer::singleShot(500, this, [this, gen = trialGeneration_] {
                if (!currentTrial(gen) || test_) return;
                if (abort_ || stopIfSuspended()) { reset(tr("Interrupted between loads")); return; }
                runTest();
            });
            return;
        }
    }
    // Allow the Health kernel-event debounce to flush before interpreting this result.
    const auto generation = trialGeneration_;
    QTimer::singleShot(2500, this, [this, generation] {
        if (!currentTrial(generation)) return;
        if (abort_) { reset(tr("Cancelled after CPU test")); return; }
        validateFaultLog(outcome_);
    });
}

void CoSearchDialog::scanKernel(std::function<void(bool, const QJsonArray &, quint64)> then) {
    // health-reader (read-only, silent polkit) reads /dev/kmsg directly. health.log is not used: with
    // kernel.dmesg_restrict=1 the Health tab persists events only every 5 minutes, and the file does not
    // exist until the first event, so it can neither prove a clean trial nor be relied on to exist.
    privileged::run(privileged::helperPath("health-reader"), QJsonObject{{"since", double(kmsgSeq_)}}, this,
        [then](const privileged::Result &r) {
            then(r.ok(), r.json.value("events").toArray(), quint64(r.json.value("last_seq").toDouble()));
        }, 30000);
}

void CoSearchDialog::validateFaultLog(Outcome o) {
    if (deferMeasurement([this, o] { validateFaultLog(o); })) return;
    const auto generation = trialGeneration_;
    scanKernel([this, o, generation](bool ok, const QJsonArray &events, quint64 last) mutable {
        if (!currentTrial(generation) || stopIfSuspended()) return;
        if (abort_) { reset(tr("Cancelled after CPU test")); return; }
        if (deferMeasurement([this] { restartInterruptedTrial(); })) return;
        // An unreadable kernel log is NOT evidence of a clean trial.
        if (!ok) { reset(tr("Cannot read classified kernel events; stopping without claiming a clean test.")); return; }
        kmsgSeq_ = std::max(kmsgSeq_, last);
        for (const QJsonValue &v : events) {
            const QJsonObject e = v.toObject();
            const QString kind = e.value("kind").toString();
            if (kind == "thermal") {
                // CPU temperature is not a CO Search stop criterion. Firmware still manages
                // its own thermal throttling/limits. A kernel emergency shutdown is different:
                // continuing to stress after a critical platform event is not defensible.
                if (e.value("level").toString() == "critical") {
                    reset(tr("Critical platform emergency event: %1").arg(e.value("title").toString()));
                    return;
                }
                note(tr("CPU throttling event observed (continuing; no CO temperature limit): %1")
                     .arg(e.value("title").toString()), theme::WARN);
                continue;
            }
            // Memory controller, fabric or SMU by its IPID: no curve value can be passed or failed on it.
            if (const QString unit = coevidence::sharedUnitName(e.value("source").toString()); kind == "mce" && !unit.isEmpty()) {
                reset(tr("Hardware error in the %1, not in a CPU core: the curve cannot be judged. Test the memory at stock timings first.").arg(unit));
                return;
            }
            if (kind == "mce" || kind == "lockup" || kind == "oops") {
                note(tr("Hardware fault reported during trial: %1").arg(e.value("title").toString()), theme::DANGER);
                o.pass = false;
            }
        }
        // Corrected errors the kernel has not polled yet: any threshold counter that moved, traced to its
        // CPU (machinecheckN belongs to CPU N).
        const QHash<QString, QString> now = mceCounters();
        for (auto i = mceBefore_.cbegin(); i != mceBefore_.cend(); ++i) {
            const auto n = now.constFind(i.key());
            if (n == now.cend() || n.value() == i.value()) continue;
            const QString bank = QFileInfo(i.key()).dir().path().section('/', -3, -2);
            note(tr("Corrected machine-check errors counted during trial (%1: %2 → %3)").arg(bank, i.value(), n.value()), theme::DANGER);
            o.pass = false;
            bool num = false;
            const int cpu = bank.section('/', 0, 0).mid(QStringLiteral("machinecheck").size()).toInt(&num);
            if (num && !o.cpus.contains(cpu)) o.cpus << cpu;
        }
        // A wrong result or a machine-check from a different stock core cannot be attributed
        // to the candidate under test. Stop instead of skewing that core's search boundary.
        if (search_->mode() == Mode::PerCore && trial_ && !trial_->perCore.isEmpty() && !o.pass) {
            QList<int> activeCpus;
            int activeCores = 0;
            for (int i = 0; i < trial_->perCore.size(); ++i) {
                if (trial_->perCore[i] == 0 || i >= search_->cores().size()) continue;
                ++activeCores;
                activeCpus.append(search_->cores()[i].cpus);
            }
            // Multiple nonzero cores means final full-set confirmation, not an isolated probe.
            if (activeCores == 1) {
                for (int cpu : o.cpus) {
                    if (!activeCpus.contains(cpu)) {
                        reset(tr("Hardware error on CPU %1 outside the isolated core; cannot attribute failure safely.").arg(cpu));
                        return;
                    }
                }
            }
        }
        if (stopIfSuspended()) return;
        if (o.interrupted && trial_ && !saveCrashGuard(*search_, *trial_)) {
            reset(tr("Cannot persist a crash guard after a stress worker crash; stopping."));
            return;
        }
        finishTrial(o);
    });
}

void CoSearchDialog::finishTrial(const Outcome &o) {
    if (deferMeasurement([this, o] { finishTrial(o); })) return;
    ++trialGeneration_;
    watch_->stop();
    QJsonArray cpus;
    for (int c : o.cpus) cpus << c;
    int probed = -1;  // per-core: the core this isolated probe was for
    if (search_->perCoreSearching())
        for (int i = 0; i < trial_->perCore.size(); ++i) if (trial_->perCore[i] != 0) probed = i;
    QJsonObject attempt{{"t", double(testStart_)}, {"what", trial_->what}, {"pass", o.pass}, {"cpus", cpus}, {"decision", int(trial_->reason)}, {"planned_seconds", trial_->seconds()}};
    if (probed >= 0) { attempt["core"] = probed; attempt["value"] = trial_->perCore[probed]; }  // the row's history tooltip
    for (auto it = trialEvidence_.constBegin(); it != trialEvidence_.constEnd(); ++it) attempt[it.key()] = it.value();
    if (!firstFailure_.isEmpty()) attempt["first_failure"] = std::exchange(firstFailure_, QJsonObject());
    attempt["observed_result"] = o.interrupted ? "interrupted" : o.pass ? "pass" : "fail";
    attempt["resolved_ms"] = QDateTime::currentMSecsSinceEpoch();
    if (search_->confirming() && cleanTime_.isValid()) {
        attempt["clean_ms"]=o.pass ? double(cleanTime_.elapsed()) : 0.0;
        if (!o.pass) cleanTime_.invalidate();
    }
    attempts_.append(attempt);
    trialEvidence_ = {};
    confirmPassed_ = search_->confirming() && o.pass;
    QStringList named;
    for (int c : o.cpus) named << QString::number(c);
    note(o.pass ? tr("Passed: %1").arg(trial_->what)
                : tr("FAILED: %1%2").arg(trial_->what, named.isEmpty() ? QString() : tr(" (CPU %1)").arg(named.join(','))),
         o.pass ? theme::OK : theme::DANGER);
    const bool repeat = confirmPassed_ && continuous_->isChecked();
    if (repeat) {
        // Continuous mode enabled during this round: it had no physical load and no timer. Count from the next round.
        if (cleanTime_.isValid())
            note(tr("Clean rounds: %1 · error-free for %2 s").arg(++cleanRounds_).arg(cleanTime_.elapsed()/1000));
        else
            note(tr("Continuous verification starts with the next round."));
        confirmPassed_ = false;
    } else {
        cleanRounds_ = 0;
        search_->report(o);
    }
    if (probed >= 0 && search_->coreState(probed).done) {
        const Core &c = search_->cores()[probed];
        note(tr("CCD%1 / %2 finished at %3: it is not tested more negative than that again.")
             .arg(c.ccd).arg(c.slot).arg(search_->coreState(probed).pass), theme::OK);
    }
    trial_.reset();
    applyTuning_->setEnabled(false);
    updateEstimate();
    // Keep the previous trial marked PENDING on disk until a subsequent candidate has
    // its own durable journal, or until stock reset completes. Its CO voltage is still
    // applied in this gap: a late reboot must invalidate THAT trial, not claim "idle".
    // A failed write for the next trial triggers reset; the old candidate stays quarantinable.
    refreshTable();
    const auto generation = trialGeneration_;
    QTimer::singleShot((repeat || (continuous_->isChecked() && search_->confirming())) ? 500 : 0, this, [this, generation] {
        if (generation == trialGeneration_ && running_ && !resetting_) step();
    });
}

bool CoSearchDialog::stopIfSuspended() {
    if (suspendInterrupted_) return true;
    const auto observed = sysinfo::suspendOffsetNs();
    if (suspendBaselineNs_ < 0) suspendBaselineNs_ = observed;
    if (!crossedSuspend(suspendBaselineNs_, observed)) return false;
    suspendInterrupted_ = true;
    finished_ = false;
    confirmPassed_ = false;
    note(tr("Search interrupted by system suspend."), theme::WARN);
    cancel();
    return true;
}

void CoSearchDialog::cancel() {
    if (preparing_) { probeCancelled_ = true; stop_->setEnabled(false); if (toolProbe_) toolProbe_->kill(); return; }
    if (recoveryBusy_) {
        recoveryCancelled_ = true; stop_->setEnabled(false);
        note(tr("Recovery cancellation requested; waiting for the current helper to finish. The journal is protected."), theme::WARN);
        return;
    }
    if (restoringProfile_) {
        abort_ = true;
        stop_->setEnabled(false);
        resume_->setEnabled(false);
        return;
    }
    if (!running_ && finalizing_) {
        abort_ = true;
        if (perfTest_) perfTest_->kill();
        else if (auto resume = std::exchange(resumeWork_, {})) resume();
        return;
    }
    if (!running_ || resetting_) return;
    abort_ = true;
    stop_->setEnabled(false);
    applyTuning_->setEnabled(false);
    if (test_ && test_->state() != QProcess::NotRunning) {
        QPointer<QProcess> pending(test_);
        stopTest(SIGTERM);
        QTimer::singleShot(3000, this, [this, pending] {
            if (pending && pending == test_) stopTest(SIGKILL);
        });
        return;
    }
    if (perfTest_ && perfTest_->state() != QProcess::NotRunning) {
        QPointer<QProcess> pending(perfTest_); perfTest_->terminate();
        QTimer::singleShot(3000,this,[pending]{ if (pending && pending->state()!=QProcess::NotRunning) pending->kill(); });
        return;
    }  // its handler resets
    if (applying_ || sceneApplying_) { note(tr("Waiting for in-flight write before resetting.")); return; }
    reset(suspendInterrupted_ ? tr("Search interrupted by system suspend.") : tr("Cancelled by user / guard"));
}

void CoSearchDialog::stopForSafeMode() {
    safeModeRequested_ = true;
    finished_ = false;
    confirmPassed_ = false;
    cancel();
}

void CoSearchDialog::reset(const QString &reason) {
    if (!running_ || resetting_) return;
    resetting_ = true;
    resumeWork_ = {};
    pausedMeasurement_ = false;
    resume_->hide();
    testElapsed_.invalidate();
    ++trialGeneration_;
    watch_->stop();
    applyTuning_->setEnabled(false);
    note(reason + tr(" — requesting stock reset."), theme::WARN);
    requestStockReset(reason);
}

void CoSearchDialog::requestStockReset(const QString &reason) {
    if (!running_ || !resetting_) return;
    // An emergency reset may have started while the search owned the lease.
    // Wait asynchronously; never let the orchestrated reset overtake a live write.
    if (privileged::resourceActive(QStringLiteral("ryzen-co-helper")) ||
        privileged::resourceActive(QStringLiteral("intel-uv-helper"))) {
        pendingStockReset_ = reason;
        return;
    }
    pendingStockReset_.reset();
    if (!cpuLease_) cpuLease_ = privileged::acquireCpuCurveLease(this);
    if (!cpuLease_) { stopFinished(false, reason + tr(" — CPU curve ownership unavailable; no reset dispatched.")); return; }
    privileged::runUntilExit(privileged::helperPath("ryzen-co-helper"), QJsonObject{{"op", "reset"}}, this,
        [this, reason](const privileged::Result &r) { stopFinished(r.ok(), reason + (r.ok() ? QString() : QStringLiteral("; reset FAILED: ") + r.message())); },
        120000, [this] { note(tr("CPU helper timed out; waiting for its actual exit before continuing."), theme::WARN); }, cpuLease_);
}

void CoSearchDialog::releaseCpuLease() {
    if (cpuLease_ && privileged::releaseCpuCurveLease(cpuLease_)) {
        cpuLease_ = 0;
        sleepInhibitor_ = {};
        operations::notifyChanged();
    }
}

bool CoSearchDialog::saveProfile(const QString &name, int margin) const {
    // Same file format as Ryzen Curve → Save Profile, so the result loads there like any other profile.
    // `margin`: points towards stock on every undervolted core (never past 0). "bios": what it was found under.
    QList<int> v = search_->values();
    for (int &x : v) x = std::min(0, x + margin);
    QJsonArray cores;
    if (search_->mode() == Mode::PerCore)
        for (int i = 0; i < search_->cores().size(); ++i)
            cores.append(QJsonObject{{"ccd", search_->cores()[i].ccd}, {"ccx", 0}, {"slot", search_->cores()[i].slot},
                                     {"coper", v[i]}, {"disabled", false}});
    int ccds = 0;
    for (const Core &c : search_->cores()) ccds = std::max(ccds, c.ccd + 1);
    const QJsonObject profile{{"version", "2.0.0"}, {"ccd_count", ccds},
                              {"coall", search_->mode() == Mode::AllCore ? QJsonValue(v.value(0)) : QJsonValue()}, {"cores", cores},
                              {"bios", biosVersion()}};
    QDir().mkpath(ryzen::profilesDir());
    QSaveFile f(ryzen::profilesDir() + '/' + name + ".json");
    const QByteArray data = QJsonDocument(profile).toJson();
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.commit();
}

void CoSearchDialog::updateResultButtons() {
    bool any = false;
    if (search_) for (int x : search_->values()) any |= x < 0;
    saveResult_->setEnabled(!operationActive() && any);
    loadResult_->setEnabled(!operationActive() && any);
}

void CoSearchDialog::saveResultAs() {
    const auto session = unlock::Manager::instance().writeSession();
    if (!session || operationActive() || !search_) return;
    const QString date = QDateTime::currentDateTime().toString("yyyy-MM-dd HHmm");
    QString name = finished_ ? tr("CO search %1").arg(date) : tr("CO search %1 (not verified)").arg(date);
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("coSaveProfile"));
    dlg.setWindowTitle(tr("Save Result as Profile"));
    auto *form = new QFormLayout(&dlg);
    if (!finished_) {
        auto *warn = new QLabel(tr("This search did not finish its verification: these values passed only the tests run so far."));
        warn->setWordWrap(true);
        theme::setLiveSheet(warn, [] { return QStringLiteral("color: %1;").arg(theme::WARN); });
        form->addRow(warn);
    }
    auto *nameEdit = new QLineEdit(name);
    nameEdit->setMinimumWidth(320);
    form->addRow(tr("Profile name:"), nameEdit);
    auto *margin = new QSpinBox;
    margin->setRange(0, 5);
    margin->setSuffix(tr(" point(s) towards stock"));
    margin->setToolTip(tr("Saved value = found value + margin on every undervolted core (never past 0). Many users keep 1-2 "
                          "points of margin for daily use."));
    form->addRow(tr("Margin:"), margin);
    auto *box = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form->addRow(box);
    connect(box, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    if (dlg.exec() != QDialog::Accepted) return;
    name = nameEdit->text().trimmed();
    if (name.isEmpty()) return;
    if (name.contains('/') || name.contains('\\') || name.startsWith('.') || name.size() > 100) {
        QMessageBox::warning(this, tr("Invalid name"), tr("Use a name without '/' or '\\', not starting with '.', up to 100 characters."));
        return;
    }
    if (QFileInfo::exists(ryzen::profilesDir() + '/' + name + ".json") &&
        QMessageBox::question(this, tr("Overwrite profile"), tr("A profile named '%1' exists. Replace it?").arg(name),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    if (!unlock::Manager::instance().canWrite(session)) return;
    if (!saveProfile(name, margin->value())) { QMessageBox::critical(this, tr("Save failed"), tr("Could not write the profile.")); return; }
    reloadPresets();
    note((finished_ ? tr("Result saved as Ryzen Curve profile '%1'.").arg(name)
                    : tr("Result saved as Ryzen Curve profile '%1' (NOT verified: the search did not finish).").arg(name))
             + (margin->value() ? tr(" Margin: +%1 on every undervolted core.").arg(margin->value()) : QString()),
         finished_ ? theme::OK : theme::WARN);
}

void CoSearchDialog::loadResultIntoStarts() {
    if (operationActive() || !search_) return;
    const QList<int> v = search_->values();
    QStringList set;
    for (int i = 0; i < search_->cores().size(); ++i) {
        const Core &c = search_->cores()[i];
        const int key = coreKey(c.ccd, c.slot);
        if (search_->mode() == Mode::PerCore && search_->coreState(i).excluded) continue;  // stays unticked
        starts_[key] = std::clamp(v[i], ryzen::coFloor(), 0);
        set << QStringLiteral("CCD%1/%2 %3").arg(c.ccd).arg(c.slot).arg(starts_[key]);
    }
    preset_->setCurrentIndex(0);
    mode_->setCurrentIndex(mode_->findData(int(Mode::PerCore)));
    saveSettings();
    refreshTable();
    updateEstimate();
    note(tr("Result copied into the Start column: %1").arg(set.join(", ")));
}

void CoSearchDialog::watchTick() {
    if (!running_ || !trial_ || resetting_) { watch_->stop(); return; }
    QList<coevidence::Record> fresh;
    // MCA threshold counters move the moment a corrected error happens; the kernel itself may log it
    // only at its next poll (5 minutes), too late before a crash.
    const QHash<QString, QString> now = mceCounters();
    for (auto i = now.cbegin(); i != now.cend(); ++i)
        if (mceWatch_.contains(i.key()) && mceWatch_.value(i.key()) != i.value())
            if (const auto r = coevidence::fromCounterPath(i.key())) fresh << *r;
    mceWatch_ = now;
    const auto generation = trialGeneration_;
    auto keep = [this, generation](const QList<coevidence::Record> &records) {
        if (records.isEmpty() || pausedMeasurement_ || !currentTrial(generation)) return;
        for (const auto &r : records) {
            if (evidence_.size() >= 64) break;
            evidence_.append(r.toJson());
            note(tr("Watcher: %1").arg(r.text), theme::DANGER);
        }
        writeJournal();  // durable now: a crash a moment later must not lose it
    };
    keep(fresh);
    if (watchBusy_) return;
    watchBusy_ = true;
    privileged::run(privileged::helperPath("health-reader"), QJsonObject{{"since", double(watchSeq_)}}, this,
        [this, keep, generation](const privileged::Result &r) {
            // Release the single-flight slot even if the result was superseded.
            watchBusy_ = false;
            if (pausedMeasurement_ || !currentTrial(generation) || !r.ok()) return;
            watchSeq_ = std::max(watchSeq_, quint64(r.json.value("last_seq").toDouble()));
            QList<coevidence::Record> records;
            for (const QJsonValue &v : r.json.value("events").toArray()) {
                const QJsonObject e = v.toObject();
                if (e.value("kind").toString() != "mce" && e.value("kind").toString() != "lockup") continue;
                if (const auto rec = coevidence::fromEvent(e, QStringLiteral("watch-kernel"))) records << *rec;
            }
            keep(records);
        }, 30000);
}

void CoSearchDialog::stopFinished(bool resetOk, const QString &reason) {
    guard_->stop();
    watch_->stop();
    // Persist a bounded evidence record. "passed" means only the tests run here, not curve stability.
    QDir().mkpath(stateDir());
    const QString path = stateDir() + "/co-search-runs.json";
    QJsonArray values, topology;
    if (search_) {
        for (int x : search_->values()) values << x;
        for (int i = 0; i < search_->cores().size(); ++i) {
            const auto &c = search_->cores().at(i);
            QJsonArray cpus; for (int cpu : c.cpus) cpus << cpu;
            QJsonObject row{{"ccd", c.ccd}, {"slot", c.slot}, {"cpus", cpus}, {"value", values.at(i)}};
            if (search_->mode() == Mode::PerCore) {
                const auto st = search_->coreState(i);
                row["walk_done"] = st.done; row["excluded"] = st.excluded;
                row["last_pass"] = st.pass;
                if (st.failed) row["failed"] = *st.failed;
            }
            topology << row;
        }
    }
    // Fingerprint captures machine + CPU model + physical/SMT topology, not offsets.
    // Missing identity is deliberately not comparable to another missing identity.
    QString fingerprint;
    QFile machine(QStringLiteral("/etc/machine-id"));
    const QString cpu = sysinfo::cpuModel().value_or(QString());
    if (!cpu.isEmpty() && !topology.isEmpty() && machine.open(QIODevice::ReadOnly)) {
        const auto identity=machine.read(128).trimmed(); QMap<QString,QJsonArray> keys;
        for (const auto &v:topology) { const auto c=v.toObject(); keys.insert(QStringLiteral("%1/%2").arg(c.value("ccd").toInt()).arg(c.value("slot").toInt()),c.value("cpus").toArray()); }
        QJsonObject canonical; for(auto it=keys.cbegin();it!=keys.cend();++it)canonical.insert(it.key(),it.value());
        if (!identity.isEmpty() && keys.size()==topology.size()) fingerprint=QString::fromLatin1(QCryptographicHash::hash(identity+'\n'+cpu.toUtf8()+'\n'+QJsonDocument(canonical).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());
    }
    auto archiveRecord = QJsonObject{
        {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"t", QDateTime::currentSecsSinceEpoch()}, {"boot", bootId_},
        {"mode", search_ && search_->mode() == Mode::PerCore ? "per" : "all"},
        {"level", search_ ? name(search_->level()) : QString()}, {"values", values},
        {"topology", topology}, {"cpu_fingerprint",fingerprint}, {"cpu_model",cpu}, {"reset_ok", resetOk}, {"complete", finished_ && resetOk},
        {"verification_passed", finished_ && confirmPassed_},
        {"bios", biosVersion()}, {"verify_profile", verifiedProfile_}, {"notes", reason},
        {"verification_tests", search_ && search_->verification() ? cotest::toJson(*search_->verification()) : QJsonObject{}},
        {"initial_stock_chunks",initialStock_}, {"attempts", attempts_}, {"reboots", hardReboots_}};
    if (trial_ && !trialEvidence_.isEmpty()) {
        auto unresolved = trialEvidence_; unresolved["what"] = trial_->what;
        unresolved["observed_result"] = QStringLiteral("unknown");
        archiveRecord["unresolved_event"] = unresolved;
    }
    const bool archived = coarchive::append(path, archiveRecord);
    trialEvidence_ = {};
    if (!archived && !quitting_) note(tr("Could not save CO session history; existing archive was preserved."), theme::WARN);
    // Keep the journal through a freeze, application quit or system suspend for recovery.
    // Never erase evidence merely because the algorithm finished: an unsuccessful stock
    // reset can leave the last CO value applied and the recovery journal is still needed.
    if (resetOk && (quitting_ || suspendInterrupted_) && search_) {
        cleanExit_ = trial_.has_value();
        writeJournal();
    } else if (resetOk && journalSnapshot_) {
        if (!corecovery::remove(journalPath(), journalSnapshot_))
            note(tr("Cannot remove the CO search journal"), theme::WARN);
        journalSnapshot_.reset();
    }
    finalizing_ = resetOk && !quitting_;
    running_ = false;
    resetting_ = false;
    sceneApplying_ = false;
    replay_.reset();
    updateEstimate();
    trial_.reset();
    if (resetOk) estimate_->setText(tr("Search load remaining: 0 s. Throughput comparison and scene restoration are separate."));
    else estimate_->setText(tr("Remaining time unknown: stock reset was not confirmed."));
    operations::notifyChanged();
    if (quitting_) { releaseCpuLease(); return; }
    if (!resetOk) releaseCpuLease();
    for (QWidget *w : std::initializer_list<QWidget *>{go_, mode_, level_, limit_, scene_, testPreset_, verifyBtn_, guardsBtn_}) w->setEnabled(!finalizing_);
    stop_->setEnabled(false);
    refreshTable();
    updateResultButtons();
    note(reason, resetOk ? nullptr : theme::DANGER);
    // Searches run for hours, mostly unattended: say how it ended, outside the window too.
    {
        QStringList v;
        if (search_) for (int x : search_->values()) v << QString::number(x);
        const QString title = !resetOk ? tr("CO Search: reset FAILED")
                            : finished_ ? tr("CO Search finished") : tr("CO Search stopped");
        const QString body = !resetOk ? tr("The CPU curve could not be reset. Use Ryzen Curve → Reset, or reboot.")
                           : reason + (v.isEmpty() ? QString() : QStringLiteral("\n") + tr("Values: %1").arg(v.join(' ')));
        notifier_->notify(QStringLiteral("co-search"), title, body,
                          {NotifyAction{tr("Show"), [this] { show(); raise(); activateWindow(); }}}, 0, [] {});
    }
    if (!resetOk) {
        QMessageBox::critical(this, tr("Reset failed"), tr("CPU curve reset could not be confirmed. Use Ryzen Curve → Reset, or reboot before continuing."));
        return;
    }
    if (finished_ && search_) {
        QStringList v;
        for (int x : search_->values()) v << QString::number(x);
        const QString date = QDateTime::currentDateTime().toString("yyyy-MM-dd HHmm");
        const QString baseName = verifiedProfile_.isEmpty() ? QStringLiteral("CO search %1").arg(date)
                                                           : QStringLiteral("%1 (verified %2)").arg(verifiedProfile_.left(60), date);
        QString profile = baseName;
        for (int suffix = 2; QFileInfo::exists(ryzen::profilesDir() + '/' + profile + ".json"); ++suffix)
            profile = baseName + QStringLiteral(" (%1)").arg(suffix);
        const bool saved = saveProfile(profile);
        reloadPresets();  // the result can be the next search's preset
        note(tr("SMU reset confirmed. Result: %1. %2").arg(v.join(' '),
             !saved ? tr("Saving the profile FAILED.")
                               : tr("Saved as Ryzen Curve profile '%1': load and apply it there. Many users keep 1-2 points of margin "
                                    "above a searched value for daily use; run long tests before relying on it.").arg(profile)),
             saved ? theme::OK : theme::DANGER);
    } else {
        note(tr("SMU reset confirmed. The search did not finish; nothing was saved automatically. Save result keeps the "
                "values found so far, marked as not verified."), theme::WARN);
    }
    // Keep the CPU lease through the tracked restoration transaction, including
    // its CPU steps. A queued/replaced request with the same name is not a receipt.
    auto finishRestoration = [this] {
        guard_->stop();
        resumeWork_ = {};
        pausedMeasurement_ = false;
        resume_->hide();
        stop_->setEnabled(false);
        releaseCpuLease();
        finalizing_ = false;
        operations::notifyChanged();
        go_->setEnabled(!operationActive());
        for (QWidget *w : std::initializer_list<QWidget *>{mode_, level_, limit_, scene_, testPreset_, verifyBtn_, guardsBtn_}) w->setEnabled(!operationActive());
        updateEstimate();
        estimate_->setText(tr("Search load remaining: 0 s. Throughput comparison and scene restoration are separate."));
        updateResultButtons();
    };
    auto restoreScene = [this, finishRestoration] {
        guard_->stop();
        if (quitting_ || safeModeRequested_) { finishRestoration(); return; }
        auto *win = parentWidget() ? qobject_cast<MainWindow *>(parentWidget()->window()) : nullptr;
        if (scenes::activeScene() == priorScene_) { finishRestoration(); return; }
        if (priorScene_.isEmpty() && !before_.known) { note(tr("No scene was active before the search: the CO search scene stays applied.")); finishRestoration(); return; }
        if (!win || !win->scenes()) {
            note(tr("Previous scene restoration could not be started."), theme::WARN);
            finishRestoration(); return;
        }
        note(priorScene_.isEmpty() ? tr("Putting the power profile and the optimizations from before the search back.")
                                   : tr("Applying the previous scene '%1' again.").arg(priorScene_));
        const QPointer<CoSearchDialog> alive(this);
        if (!win->scenes()->applyTracked(priorScene_, cpuLease_, [alive, finishRestoration](const QString &outcome, bool) {
            if (!alive) return;
            alive->note(tr("Previous scene restoration: %1. See Scene Execution Log.").arg(scenes::outcomeLabel(outcome)),
                        outcome == QStringLiteral("returned_unverified") ? theme::INFO : theme::WARN);
            finishRestoration();
        }, true, before_)) {
            note(tr("Previous scene restoration could not be started."), theme::WARN);
            finishRestoration();
        }
    };
    // Stock run now, under the same scene and on a CPU as warm as the curve's run; the scene changes after it.
    if (!curveRun_.isEmpty() && !safeModeRequested_) { guard_->start(); compareThroughput(restoreScene); }
    else restoreScene();
}
