#include "calibrationdatadialog.h"

#include "abcoverage.h"
#include "abverify.h"
#include "autotunereport.h"
#include "calibrationcoverage.h"
#include "calibrationmath.h"
#include "charts.h"
#include "diagsources.h"
#include "profilediff.h"
#include "tablefit.h"

#include <QAbstractItemView>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTabWidget>
#include <QTableWidget>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <climits>
#include <cmath>

static QString tr(const char *text) { return QCoreApplication::translate("OptimizeTab", text); }

/// A finite number as text, "Unknown" for anything else.
static QString number(const QJsonValue &v) { return v.isDouble() && std::isfinite(v.toDouble()) ? QString::number(v.toDouble(),'g',8) : tr("Unknown"); }

static QWidget *sessionsPage(const QJsonObject &sig) {
    auto *table=new QTableWidget; table->setColumnCount(5); table->setHorizontalHeaderLabels({tr("Session"),tr("Phase ID"),tr("Kernel"),tr("Power source"),tr("Records")}); table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    QMap<QString,int> counts; QMap<QString,QStringList> fields;
    for(const auto &v:sig.value("rows").toArray()) { const auto r=v.toObject(); const QStringList cells{profilediff::display(r.value("s")),profilediff::display(r.value("ph")),r.value("k").toString(),r.value("ps").toString()}; const auto key=QString::fromUtf8(QJsonDocument(QJsonArray::fromStringList(cells)).toJson(QJsonDocument::Compact)); ++counts[key]; fields[key]=cells; }
    for(auto it=counts.cbegin();it!=counts.cend();++it) { int row=table->rowCount(); table->insertRow(row); const auto cells=fields.value(it.key()); for(int c=0;c<4;++c)table->setItem(row,c,new QTableWidgetItem(cells[c])); table->setItem(row,4,new QTableWidgetItem(QString::number(it.value()))); }
    auto *sessionPage=new QWidget; auto *sessionLayout=new QVBoxLayout(sessionPage);
    auto *sessionSearch=new QLineEdit;sessionSearch->setPlaceholderText(tr("Filter session, phase, kernel or power source…"));sessionLayout->addWidget(sessionSearch);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::SingleSelection);table->setSortingEnabled(true);sessionLayout->addWidget(table,1);
    auto *sessionDetail=new QPlainTextEdit;sessionDetail->setReadOnly(true);sessionLayout->addWidget(sessionDetail,1);
    const auto frozenRows=sig.value("rows").toArray();
    QObject::connect(table,&QTableWidget::itemSelectionChanged,sessionPage,[table,sessionDetail,frozenRows,sig] {
        const int r=table->currentRow();if(r<0 || !table->item(r,0)){sessionDetail->clear();return;}
        const QStringList selected{table->item(r,0)->text(),table->item(r,1)->text(),table->item(r,2)->text(),table->item(r,3)->text()};
        QJsonArray rows,baselines;QSet<QString> contexts;
        for(const auto &v:frozenRows){const auto o=v.toObject();if(QStringList{profilediff::display(o.value("s")),profilediff::display(o.value("ph")),o.value("k").toString(),o.value("ps").toString()}!=selected)continue;rows.append(v);const auto cx=o.value("cx").toString();if(!cx.isEmpty())contexts.insert(cx);}
        // Baselines carry session and named phase, not row kernel. Keep them
        // separately labelled as same-session candidates, not exact matches.
        for(const auto &v:sig.value("baselines").toArray())if(profilediff::display(v.toObject().value("sess"))==selected.at(0))baselines.append(v);
        QJsonObject descriptors;for(const auto &cx:contexts)if(sig.value("contexts").toObject().contains(cx))descriptors.insert(cx,sig.value("contexts").toObject().value(cx));
        const QJsonObject evidence{{"session",selected.at(0)},{"phase",selected.at(1)},{"kernel",selected.at(2)},{"power_source",selected.at(3)},{"contexts",descriptors},{"same_session_baseline_candidates",baselines},{"rows",rows}};
        sessionDetail->setPlainText(profilediff::display(evidence));
    });
    QObject::connect(sessionSearch,&QLineEdit::textChanged,sessionPage,[table,sessionDetail](const QString &q){table->clearSelection();sessionDetail->clear();TableFit::filter(table, q);});
    return sessionPage;
}

static QWidget *coveragePage(const QJsonObject &sig) {
    auto *coverage = new QTableWidget; coverage->setColumnCount(12);
    coverage->setHorizontalHeaderLabels({tr("Phase ID"), tr("Kernel"), tr("Context"), tr("Power source"), tr("Records"), tr("Latency"), tr("Throughput"), tr("Power"), tr("Memory"), tr("Unknown / nonpositive weight"),tr("Latest record"),tr("Benchmark versions")});
    coverage->setEditTriggers(QAbstractItemView::NoEditTriggers);
    coverage->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    for (const auto &g : calibrationcoverage::summarize(sig.value("rows").toArray())) {
        const int row = coverage->rowCount(); coverage->insertRow(row);
        QStringList cells; for (const auto &field : g.fields) cells << (field.isEmpty() ? tr("Unknown") : field);
        cells << QString::number(g.rows);
        for (auto n : g.measured) cells << QStringLiteral("%1 / %2").arg(n).arg(g.rows);
        cells << QString::number(g.unknownWeight);
        cells << (g.latest ? QDateTime::fromSecsSinceEpoch(g.latest).toString(Qt::ISODate) : tr("Unknown"));
        auto versions=g.benchmarkVersions.values(); std::sort(versions.begin(),versions.end());
        QStringList versionNames; for(int bv:versions) versionNames << QString::number(bv);
        if(g.unknownBenchmark) versionNames << tr("Unknown (%1 records)").arg(g.unknownBenchmark);
        cells << versionNames.join(QStringLiteral(", "));
        for (int c = 0; c < cells.size(); ++c) coverage->setItem(row,c,new QTableWidgetItem(cells.at(c)));
    }
    auto *page = new QWidget; auto *coverageLayout = new QVBoxLayout(page);
    auto *coverageHint = new QLabel(tr("Counts of recorded finite objective values, grouped by phase, kernel, context and power source. Null values are not measurements. These counts do not establish model validity or sufficient coverage."));
    coverageHint->setWordWrap(true); coverageLayout->addWidget(coverageHint); coverageLayout->addWidget(coverage,1);
    return page;
}

// Descriptive comparison only. Match the actual fingerprint tolerance, without claiming
// that a successful identity comparison means a usable fitted model.
static QWidget *compatibilityPage(const QJsonObject &sig) {
    auto *validity = new QPlainTextEdit; validity->setReadOnly(true);
    const auto fp = sig.value("fingerprint").toObject();
    const auto product = (diagsrc::read(QStringLiteral("/sys/class/dmi/id/product_name")) + QLatin1Char(' ') +
        diagsrc::read(QStringLiteral("/sys/class/dmi/id/product_version"))).trimmed();
    const auto bios = diagsrc::read(QStringLiteral("/sys/class/dmi/id/bios_version"));
    const auto cpuMatch = QRegularExpression(QStringLiteral("(?m)^model name\\s*:\\s*([^\\r\\n]+)")).match(diagsrc::read(QStringLiteral("/proc/cpuinfo")));
    const auto memMatch = QRegularExpression(QStringLiteral("(?m)^MemTotal:\\s*([0-9]+)\\s*kB")).match(diagsrc::read(QStringLiteral("/proc/meminfo")));
    bool ramOk = false; const auto ram = memMatch.captured(1).toULongLong(&ramOk)/1024;
    const double oldRam = fp.value("ram_mib").toDouble(-1);
    QStringList checks;
    const auto compareText = [&checks](const QString &label, const QString &saved, const QString &current) {
        checks << tr("%1: saved %2 / current %3 — %4").arg(label,
            saved.isEmpty()?tr("Unknown"):saved, current.isEmpty()?tr("Unknown"):current,
            saved.isEmpty() || current.isEmpty()?tr("Unknown"):saved==current?tr("Match"):tr("Different"));
    };
    compareText(tr("Product"),fp.value("product").toString(),product);
    compareText(tr("CPU"),fp.value("cpu").toString(),cpuMatch.captured(1).trimmed());
    compareText(tr("BIOS"),fp.value("bios").toString(),bios);
    if (ramOk && ram > 0 && oldRam > 0 && oldRam <= 9007199254740991. && std::trunc(oldRam)==oldRam)
        checks << tr("RAM: saved %1 / current %2 MiB — %3 (saved RAM tolerance 2%)").arg(oldRam,0,'f',0).arg(ram).arg(calibrationmath::ramMatches(static_cast<quint64>(oldRam),ram)?tr("Match"):tr("Different"));
    else checks << tr("RAM comparison unavailable.");
    checks << tr("Current kernel: %1").arg(diagsrc::read(QStringLiteral("/proc/sys/kernel/osrelease")));
    checks << tr("BIOS differences alone do not invalidate a signature. Kernel, benchmark version, context and power source affect model evidence; this view is not the solver's validity decision.");
    validity->setPlainText(checks.join(QLatin1Char('\n')));
    return validity;
}

// predcheck is emitted by calib::note_predcheck_in. No inferred pairing across runs.
static QWidget *predictionsPage(const QJsonObject &sig) {
    auto *predictionPage = new QWidget; auto *predictionLayout = new QVBoxLayout(predictionPage);
    auto *predictionFilter = new QLineEdit; predictionFilter->setPlaceholderText(tr("Filter source, phase, goal or session"));
    auto *predictionSummary = new QLabel; predictionSummary->setWordWrap(true);
    auto *predictionTable = new QTableWidget; predictionTable->setColumnCount(10);
    predictionTable->setHorizontalHeaderLabels({tr("Time"),tr("Session"),tr("Source"),tr("Phase"),tr("Goal"),tr("Predicted"),tr("Uncertainty (SD)"),tr("Measured"),tr("Error (measured − predicted)"),tr("Standardized error")});
    predictionTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    predictionTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    auto *predictionChart = new LineChart;
    predictionLayout->addWidget(predictionFilter); predictionLayout->addWidget(predictionSummary);
    predictionLayout->addWidget(predictionTable,2); predictionLayout->addWidget(predictionChart,1);
    const auto records = sig.value("predcheck").toArray();
    auto refillPrediction = [records,predictionFilter,predictionSummary,predictionTable,predictionChart] {
        predictionTable->setRowCount(0); QVector<LineChart::Point> points;
        qsizetype valid=0, inside=0, invalid=0; bool gap=false; QStringList previousGroup;
        const auto begin=std::max(qsizetype(0),records.size()-200);
        const auto filter=predictionFilter->text().trimmed();
        for (qsizetype i=begin;i<records.size();++i) {
            const auto r=records.at(i).toObject();
            const QStringList meta{profilediff::display(r.value("t")),profilediff::display(r.value("sess")),r.value("src").toString(),r.value("phase").toString(),r.value("goal").toString()};
            if (!filter.isEmpty() && !meta.join(QLatin1Char(' ')).contains(filter,Qt::CaseInsensitive)) { gap=true; continue; }
            const auto mu=r.value("mu"),sd=r.value("sd"),obs=r.value("obs");
            const auto result = mu.isDouble() && sd.isDouble() && obs.isDouble() ? calibrationmath::prediction(mu.toDouble(),sd.toDouble(),obs.toDouble()) : std::optional<calibrationmath::Prediction>{};
            QStringList cells=meta;
            const auto displayNumber=[](const QJsonValue &v) { return v.isDouble() && std::isfinite(v.toDouble()) ? QString::number(v.toDouble(),'g',12) : tr("Unknown"); };
            cells << displayNumber(mu) << displayNumber(sd) << displayNumber(obs);
            if (result) {
                ++valid; if(result->withinTwoSigma) ++inside;
                cells << QString::number(result->error,'g',12) << QString::number(result->z,'g',12);
                const QStringList group{meta.at(1),meta.at(2),meta.at(3),meta.at(4)};
                points.append({double(i+1),result->z,meta.join(QStringLiteral(" / ")),gap || group!=previousGroup}); gap=false; previousGroup=group;
            } else { ++invalid; gap=true; cells << tr("Unknown") << tr("Unknown"); }
            const int row=predictionTable->rowCount(); predictionTable->insertRow(row);
            for(int c=0;c<cells.size();++c) predictionTable->setItem(row,c,new QTableWidgetItem(cells.at(c)));
        }
        predictionChart->setPoints(points,QStringLiteral(" SD"));
        predictionSummary->setText(tr("Last 200 records at most; %1 valid, %2 invalid, %3 within ±2 SD. Historical objective utility, not FPS or a probability of success. Chart X is record order, not elapsed time.").arg(valid).arg(invalid).arg(inside));
    };
    QObject::connect(predictionFilter,&QLineEdit::textChanged,predictionPage,refillPrediction); refillPrediction();
    return predictionPage;
}

// The historical signature stores actual paired ABBA measurements; retain the raw
// record as well. Never reconstruct a pair or infer that a saved result is valid today.
static QWidget *abPage(const QJsonObject &sig) {
    auto *page = new QWidget; auto *abLayout = new QVBoxLayout(page);
    auto *abHint = new QLabel(tr("Historical paired benchmark evidence. Gains are objective utility differences, not FPS. The decision interval can differ from the nominal 95% interval for sequential runs. No benchmark or tuning is started."));
    abHint->setWordWrap(true); abLayout->addWidget(abHint);
    auto *abFilter = new QLineEdit; abFilter->setPlaceholderText(tr("Filter preset, goal, phase or context")); abLayout->addWidget(abFilter);
    auto *abTable = new QTableWidget(0, 10);
    abTable->setHorizontalHeaderLabels({tr("Time"),tr("Preset"),tr("Goal"),tr("Phase ID"),tr("Context"),tr("Complete blocks"),tr("Mean gain"),tr("Standard error"),tr("Decision interval"),tr("Historical result")});
    abTable->setEditTriggers(QAbstractItemView::NoEditTriggers); abTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    abTable->setSelectionMode(QAbstractItemView::SingleSelection); abTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    abLayout->addWidget(abTable,2);
    auto *abDetails = new QPlainTextEdit; abDetails->setReadOnly(true); abLayout->addWidget(abDetails,1);
    const auto verification = sig.value("verify").toArray();
    const auto contexts = sig.value("contexts").toObject();
    const auto pair = [](const QJsonValue &v) -> std::optional<abverify::Pair> {
        const auto a=v.toArray(); if(a.size()!=2 || !a[0].isDouble() || !a[1].isDouble()) return {};
        const abverify::Pair p{a[0].toDouble(),a[1].toDouble()};
        return abverify::finite(p) ? std::optional<abverify::Pair>(p) : std::nullopt;
    };
    const auto count = [](const QJsonValue &v) { const double n=v.toDouble(-1); return v.isDouble() && n>=0 && n<=INT_MAX && std::trunc(n)==n ? int(n) : -1; };
    const auto refillAb = [=] {
        abTable->setRowCount(0); abDetails->clear();
        const auto filter=abFilter->text().trimmed();
        const auto begin=std::max(qsizetype(0),verification.size()-200);
        for(qsizetype i=begin;i<verification.size();++i) {
            const auto r=verification.at(i).toObject();
            const QStringList meta{profilediff::display(r.value("t")),r.value("preset").toString(),r.value("goal").toString(),r.value("phase").toString(),r.value("cx").toString()};
            if(!filter.isEmpty() && !meta.join(QLatin1Char(' ')).contains(filter,Qt::CaseInsensitive)) continue;
            abverify::Evidence e;
            e.schema=r.value("verification_v").toDouble(-1)==1. || r.value("verification_v").toDouble(-1)==2. || r.value("verification_v").toDouble(-1)==3.; e.paired=r.value("paired").toBool();
            e.complete=r.value("complete").toBool(); e.passed=r.value("passed").toBool();
            e.ended=r.value("ended_early").isString();
            e.validFlags=r.value("paired").isBool() && r.value("complete").isBool() && r.value("passed").isBool() && (e.ended || r.value("ended_early").isNull());
            e.validContext=!meta.at(4).isEmpty() && contexts.value(meta.at(4)).isObject() && r.value("verified_values").isObject();
            e.rounds=count(r.value("rounds")); e.skipped=r.value("skipped").isArray()?int(r.value("skipped").toArray().size()):-1;
            e.presetOoms=count(r.value("oom_kills").toObject().value("preset"));
            e.gain=pair(r.value("gain")); e.decision=pair(r.value("decision_ci"));
            QString state;
            switch(abverify::status(e)) {
            case abverify::Status::ReportedPass: state=tr("Reported pass (historical)"); break;
            case abverify::Status::NotPassed: state=tr("Not passed"); break;
            case abverify::Status::Incomplete: state=tr("Incomplete measurement"); break;
            case abverify::Status::Inconsistent: state=tr("Inconsistent record"); break;
            default: state=tr("Unknown evidence"); break;
            }
            QStringList cells=meta;
            cells << (e.rounds<0?tr("Unknown"):QString::number(e.rounds));
            const bool gainOk=e.gain && abverify::validEstimate(*e.gain);
            cells << (gainOk?QString::number(e.gain->first,'g',8):tr("Unknown")) << (gainOk?QString::number(e.gain->second,'g',8):tr("Unknown"));
            cells << (e.decision && abverify::validInterval(*e.decision)?QStringLiteral("%1 … %2").arg(e.decision->first,0,'g',8).arg(e.decision->second,0,'g',8):tr("Unknown")) << state;
            const int row=abTable->rowCount(); abTable->insertRow(row);
            for(int c=0;c<cells.size();++c) { auto *item=new QTableWidgetItem(cells.at(c).isEmpty()?tr("Unknown"):cells.at(c)); item->setData(Qt::UserRole,qlonglong(i)); abTable->setItem(row,c,item); }
        }
        if(abTable->rowCount()) abTable->selectRow(abTable->rowCount()-1);
    };
    QObject::connect(abTable,&QTableWidget::itemSelectionChanged,page,[=] {
        const auto items=abTable->selectedItems(); if(items.isEmpty()) {abDetails->clear();return;}
        const auto index=items.first()->data(Qt::UserRole).toLongLong();
        if(index<0 || index>=verification.size()) return;
        const auto r=verification.at(index).toObject();
        QStringList lines{tr("Coverage:")};
        for (const auto &l : abcoverage::lines(abcoverage::of(r))) lines << QStringLiteral("  ") + l;
        lines << tr("Recorded context: %1").arg(profilediff::display(contexts.value(r.value("cx").toString())));
        lines += QStringList{
            tr("Nominal 95% interval: %1").arg(profilediff::display(r.value("ci95"))),
            tr("Skipped settings: %1").arg(profilediff::display(r.value("skipped"))),
            tr("OOM counts: %1").arg(profilediff::display(r.value("oom_kills"))),
            tr("Early termination: %1").arg(profilediff::display(r.value("ended_early"))),
            tr("Measured objective gain / SE:")};
        const auto objectives=r.value("objectives").toObject();
        for(auto it=objectives.constBegin();it!=objectives.constEnd();++it) {
            const auto value=pair(it.value()); lines << QStringLiteral("%1: %2").arg(it.key(),value && abverify::validEstimate(*value)?QStringLiteral("%1 / %2").arg(value->first,0,'g',8).arg(value->second,0,'g',8):tr("Unknown"));
        }
        lines << tr("Verified settings (historical):") << profilediff::display(r.value("verified_values"));
        abDetails->setPlainText(lines.join(QLatin1Char('\n')));
    });
    QObject::connect(abFilter,&QLineEdit::textChanged,page,refillAb); refillAb();
    return page;
}

static QWidget *gamesPage(const QJsonObject &sig) {
    auto *gamePage=new QWidget; auto *gameLayout=new QVBoxLayout(gamePage);
    auto *gameHint=new QLabel(tr("Matched results use two reference launches with the same recorded conditions. The synthetic load prediction is shown in model units. Game results show frame-time change in percent."));
    gameHint->setWordWrap(true); gameLayout->addWidget(gameHint);
    auto *gameFilter=new QLineEdit; gameFilter->setPlaceholderText(tr("Filter game sessions")); gameLayout->addWidget(gameFilter);
    auto *gameTabs=new QTabWidget; gameLayout->addWidget(gameTabs,1);
    auto makeGameTable=[&](const QString &title) {
        auto *table=new QTableWidget(0,8);
        table->setHorizontalHeaderLabels({tr("Game"),tr("Start"),tr("Session ID"),tr("Median (ms)"),tr("Tail (ms)"),tr("Pacing (ms)"),tr("Frames"),tr("Comparison")});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        gameTabs->addTab(table,title);
        return table;
    };
    // Per game: the preset launches against the reference launches, all of them together.
    auto *summaryTable=new QTableWidget(0,7);
    summaryTable->setHorizontalHeaderLabels({tr("Game"),tr("Workload"),tr("Reference launches"),tr("Preset launches"),
        tr("Median reduction (95% interval)"),tr("Worst 1% reduction (95% interval)"),tr("Pacing reduction (95% interval)")});
    summaryTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    summaryTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    for(const auto &entry:sig.value("field_summary").toArray()) {
        const auto s=entry.toObject();
        const auto figure=[&](const char *key) {return autotunereport::frameReduction(s.value(QLatin1String(key)).toObject());};
        const QStringList cells{s.value("game").toString(),s.value("workload").toString(),QString::number(s.value("a").toInt()),
            QString::number(s.value("b").toInt()),figure("med"),figure("tail"),figure("pacing")};
        const int row=summaryTable->rowCount(); summaryTable->insertRow(row);
        for(int column=0;column<cells.size();++column) summaryTable->setItem(row,column,new QTableWidgetItem(cells.at(column)));
    }
    summaryTable->resizeColumnsToContents();
    auto *matchedTable=makeGameTable(tr("Matched"));
    auto *unmatchedTable=makeGameTable(tr("Unmatched"));
    auto *gameDetails=new QPlainTextEdit; gameDetails->setReadOnly(true);
    gameDetails->setMaximumHeight(180); gameLayout->addWidget(gameDetails);
    const auto sessions=sig.value("fs").toArray();
    QHash<QString,QJsonObject> comparisons;
    QSet<QString> references;
    for(const auto &entry:sig.value("field_comparisons").toArray()) {
        const auto comparison=entry.toObject();
        const auto id=comparison.value("id").toString();
        if(id.isEmpty()) continue;
        comparisons.insert(id,comparison);
        for(const auto &reference:comparison.value("references").toArray())
            if(reference.isString()) references.insert(reference.toString());
    }
    const auto refillGame=[=] {
        matchedTable->setRowCount(0);
        unmatchedTable->setRowCount(0);
        gameDetails->clear();
        const auto filter=gameFilter->text().trimmed();
        const auto begin=std::max(qsizetype(0),sessions.size()-400);
        for(qsizetype i=begin;i<sessions.size();++i) {
            const auto record=sessions.at(i).toObject();
            const QString game=record.value("game").toString(), id=record.value("id").toString();
            if(!filter.isEmpty() && !game.contains(filter,Qt::CaseInsensitive)) continue;
            const auto comparison=comparisons.value(id);
            const bool reference=references.contains(id);
            auto *table=comparison.isEmpty() && !reference ? unmatchedTable : matchedTable;
            const auto format=[&](const QJsonValue &v) {return v.isDouble()?number(v):tr("Unknown");};
            const auto start=record.value("start");
            const auto prediction=comparison.value("prediction").toObject();
            QString result, detail;
            if(!comparison.isEmpty()) {
                result=tr("Median reduction %1%").arg(format(comparison.value("med")));
                detail=tr("Median reduction %1%, tail reduction %2%, pacing reduction %3%")
                    .arg(format(comparison.value("med")),format(comparison.value("tail")),format(comparison.value("pacing")));
                const bool hasPrediction=prediction.value("mean").isDouble() && prediction.value("sd").isDouble();
                detail+=QLatin1Char('\n')+(hasPrediction
                    ? tr("Synthetic gaming load prediction %1 ± %2").arg(format(prediction.value("mean")),format(prediction.value("sd")))
                    : tr("No synthetic load prediction for these recorded conditions."));
                detail+=QLatin1Char('\n')+tr("Matching group %1").arg(comparison.value("group").toString());
                detail+=QLatin1Char('\n')+tr("Reference sessions %1").arg(profilediff::display(comparison.value("references")));
            } else if(reference) {
                result=tr("Reference launch");
            }
            const QStringList cells{game.isEmpty()?tr("Unknown"):game,format(start),id.isEmpty()?tr("Unknown"):id,
                format(record.value("med")),format(record.value("tail")),format(record.value("pacing")),format(record.value("n")),result};
            const int row=table->rowCount(); table->insertRow(row);
            for(int column=0;column<cells.size();++column) {
                auto *item=new QTableWidgetItem(cells.at(column));
                if(column==0) item->setData(Qt::UserRole,detail+QLatin1Char('\n')+profilediff::display(record));
                table->setItem(row,column,item);
            }
        }
    };
    for(auto *table:{matchedTable,unmatchedTable}) {
        QObject::connect(table,&QTableWidget::itemSelectionChanged,gamePage,[table,gameDetails] {
            const auto *item=table->item(table->currentRow(),0);
            gameDetails->setPlainText(item?item->data(Qt::UserRole).toString().trimmed():QString());
        });
    }
    QObject::connect(gameTabs,&QTabWidget::currentChanged,gamePage,[=](int index) {
        if(index>1) { gameDetails->clear(); return; }
        auto *table=index==0?matchedTable:unmatchedTable;
        const auto *item=table->item(table->currentRow(),0);
        gameDetails->setPlainText(item?item->data(Qt::UserRole).toString().trimmed():QString());
    });
    QObject::connect(gameFilter,&QLineEdit::textChanged,gamePage,refillGame); refillGame();
    if(matchedTable->rowCount()==0) gameTabs->setCurrentIndex(1);
    gameTabs->addTab(summaryTable,tr("Per game"));
    return gamePage;
}

static QWidget *qualityPage(const QJsonObject &sig) {
    auto *page=new QWidget; auto *qualityLayout=new QVBoxLayout(page);
    auto *qualityTable=new QTableWidget(0,9);
    qualityTable->setHorizontalHeaderLabels({tr("Session"),tr("Phase ID"),tr("Runs"),tr("Reference runs"),tr("Weak when recorded"),tr("Weak now"),tr("Dropped measurements"),tr("Refused measurements"),tr("Ended early")});
    qualityTable->setEditTriggers(QAbstractItemView::NoEditTriggers); qualityTable->setSelectionBehavior(QAbstractItemView::SelectRows); qualityTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    for(int c:{4,5}) qualityTable->horizontalHeaderItem(c)->setToolTip(tr("Weak when recorded: counted when the session ended, over all its runs. Weak now: by the rules of today, over the runs that are still in the file. Old runs leave it."));
    qualityLayout->addWidget(qualityTable,1);
    auto *qualityDetails=new QPlainTextEdit; qualityDetails->setReadOnly(true); qualityLayout->addWidget(qualityDetails,1);
    const auto quality=sig.value("quality").toArray();
    const auto weakNow=calibrationcoverage::weakNow(sig);
    for(qsizetype i=std::max(qsizetype(0),quality.size()-1000);i<quality.size();++i) {
        const auto record=quality.at(i).toObject(); const int r=qualityTable->rowCount(); qualityTable->insertRow(r); int c=0;
        for(const char *key:{"sess","phase","runs","refs","weak","dropped","refused","ended_early"}) {
            auto *item=new QTableWidgetItem(profilediff::display(record.value(QLatin1String(key))));
            if(c==0) item->setData(Qt::UserRole,qlonglong(i));
            qualityTable->setItem(r,c++,item);
            if(QLatin1String(key)==QLatin1String("weak")) {
                const auto weak=weakNow.value({record.value("sess").toInteger(),record.value("phase").toString()});
                qualityTable->setItem(r,c++,new QTableWidgetItem(weak.kept?tr("%1 of %2").arg(weak.now).arg(weak.kept):QStringLiteral("—")));
            }
        }
    }
    QObject::connect(qualityTable,&QTableWidget::itemSelectionChanged,page,[qualityTable,qualityDetails,quality]{
        const auto *item=qualityTable->item(qualityTable->currentRow(),0); qualityDetails->setPlainText(item?profilediff::display(quality.at(item->data(Qt::UserRole).toLongLong())):QString());
    });
    qualityTable->setSortingEnabled(true);
    return page;
}

void calibrationdata::show(QWidget *parent, const QString &path, bool live) {
    QFile f(path);
    if(!QFileInfo(path).isFile() || !f.open(QIODevice::ReadOnly) || f.size() > (8LL<<20)) { QMessageBox::warning(parent,tr("Calibration Data"),tr("Signature unavailable or exceeds the 8 MiB limit.")); return; }
    const auto bytes=f.read((8LL<<20)+1);
    const auto doc=QJsonDocument::fromJson(bytes);
    if(bytes.size()>(8LL<<20) || f.error()!=QFileDevice::NoError || !doc.isObject()) { QMessageBox::warning(parent,tr("Calibration Data"),tr("Invalid signature.")); return; }
    const auto sig=doc.object();
    if(!calibrationcoverage::supportedSignature(sig)) { QMessageBox::warning(parent,tr("Calibration Data"),tr("Unsupported signature format.")); return; }
    if(sig.value("rows").toArray().size()>20000) { QMessageBox::warning(parent,tr("Calibration Data"),tr("Signature exceeds the viewer limit of 20,000 rows.")); return; }
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("calibrationData")); dlg.setWindowTitle(tr("Calibration Data")); dlg.resize(970,600);
    auto *layout=new QVBoxLayout(&dlg);
    auto *hint=new QLabel(tr("Historical records only. This viewer does not establish current model validity or modify calibration data. File timestamp: %1").arg(QFileInfo(f).lastModified().toString(Qt::ISODate))); hint->setWordWrap(true); layout->addWidget(hint);
    auto *origin = new QLabel(live ? tr("Live signature snapshot (read-only)") : tr("External signature snapshot (not installed)"));
    layout->addWidget(origin);
    auto *tabs=new QTabWidget; layout->addWidget(tabs,1);
    auto *summary=new QPlainTextEdit; summary->setReadOnly(true);
    QJsonObject meta; for(const char *key:{"version","fingerprint","on_battery","strategies","contexts"}) meta.insert(QLatin1String(key),sig.value(QLatin1String(key)));
    summary->setPlainText(profilediff::display(meta)); tabs->addTab(summary,tr("Metadata & Contexts"));
    tabs->addTab(sessionsPage(sig),tr("Measurement Sessions"));
    tabs->addTab(coveragePage(sig),tr("Measurement Coverage"));
    tabs->addTab(compatibilityPage(sig),tr("Compatibility"));
    tabs->addTab(predictionsPage(sig),tr("Prediction Checks"));
    tabs->addTab(abPage(sig),tr("Measured ABBA History"));
    tabs->addTab(gamesPage(sig),tr("Measured Game Sessions"));
    tabs->addTab(qualityPage(sig),tr("Quality"));
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);
    auto *exportSnapshot=buttons->addButton(tr("Export Snapshot…"),QDialogButtonBox::ActionRole);
    QObject::connect(exportSnapshot,&QPushButton::clicked,&dlg,[&dlg,bytes] {
        if(QMessageBox::question(&dlg,tr("Export Snapshot"),tr("This copies the complete historical signature, including hardware and game metadata. Export does not anonymize it. Continue?"))!=QMessageBox::Yes) return;
        const auto chosen=QFileDialog::getExistingDirectory(&dlg,tr("Choose a directory inside your home folder"),QDir::homePath());
        if(chosen.isEmpty()) return;
        const auto dir=QFileInfo(chosen).canonicalFilePath(), home=QFileInfo(QDir::homePath()).canonicalFilePath();
        if(dir.isEmpty() || home.isEmpty() || dir==QStringLiteral("/var/lib/centurion") || dir.startsWith(QStringLiteral("/var/lib/centurion/")) || (dir!=home && !dir.startsWith(home+QLatin1Char('/')))) { QMessageBox::warning(&dlg,tr("Export Snapshot"),tr("Choose a directory inside your home folder.")); return; }
        const auto target=QDir(dir).filePath(QStringLiteral("centurion-signature-%1.json").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
        QSaveFile out(target); out.setDirectWriteFallback(false);
        if(QFileInfo::exists(target) || !out.open(QIODevice::WriteOnly) || !out.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner) || out.write(bytes)!=bytes.size() || !out.commit()) { QMessageBox::warning(&dlg,tr("Export Snapshot"),tr("Snapshot could not be saved.")); return; }
        QMessageBox::information(&dlg,tr("Export Snapshot"),tr("Saved %1\nSHA-256: %2").arg(target,QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())));
    });
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); layout->addWidget(buttons); dlg.exec();
}
