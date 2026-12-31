// The windows of the Optimization page that only show something: run history, transaction journal, sources and
// conflicts, preset differences and the comparison of two frametime logs.
#include "frametime.h"
#include "frametimepair.h"
#include "optimizetab.h"
#include "pageparts.h"
#include "profilediff.h"
#include "tablefit.h"
#include "theme.h"
#include "tunejournal.h"
#include "tuningsemantic.h"
#include "tuningviewstate.h"
#include "workspacestate.h"

#include <QAbstractItemView>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

void OptimizeTab::showAutotuneHistory() {
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("autotuneRunHistory")); dlg.setWindowTitle(tr("Autotune Run History")); dlg.resize(1060,650);
    auto *layout=new QVBoxLayout(&dlg);
    auto *hint=new QLabel(tr("Local solver reports and staging outcomes, not applied settings or measured A/B results. Pending means no terminal response was recorded. Up to 100 runs / 4 MiB are retained."));
    hint->setWordWrap(true); layout->addWidget(hint);
    const auto path=autotuneHistoryPath();
    const auto data=path.isEmpty()?std::optional<QJsonArray>{}:tunejournal::read(path);
    if(!data) hint->setText(tr("The journal is unreadable or invalid; it has not been overwritten."));
    auto *filter=new QLineEdit; filter->setPlaceholderText(tr("Filter run ID, goal, mode or outcome…")); layout->addWidget(filter);
    auto *table=new QTableWidget(0,7); table->setHorizontalHeaderLabels({tr("Time"),tr("Goal"),tr("Mode"),tr("Outcome"),tr("Elapsed (ms)"),tr("Boot ID"),tr("Run ID")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->setSelectionBehavior(QAbstractItemView::SelectRows); table->setSelectionMode(QAbstractItemView::SingleSelection);
    QMap<QString,QJsonObject> byId; QStringList names;
    if(data) for(qsizetype i=data->size();i>0;--i) {
        const auto record=data->at(i-1).toObject(); const auto req=record.value("request").toObject(); const auto id=record.value("id").toString();
        byId.insert(id,record);
        const auto outcome=record.value("outcome").toString();
        const auto report=record.value("report").toObject();
        if((outcome=="staged" || outcome=="explore_only" || outcome=="draft_changed" || outcome=="context_changed") && report.value("ok").toBool() && report.value("preset").isObject())names<<id;
        const auto label=outcome=="pending"?tr("Pending / interrupted"):outcome=="staged"?tr("Staged in editor"):outcome=="explore_only"?tr("Explore only"):outcome=="draft_changed"?tr("Draft changed; result read-only"):outcome=="context_changed"?tr("Power profile changed; result read-only"):outcome=="timeout"?tr("Timed out"):outcome=="cancelled"?tr("Cancelled"):outcome=="output_limit"?tr("Output limit exceeded"):outcome=="failed_to_start"?tr("Helper failed to start"):outcome=="failed"?tr("Request failed"):tr("Unknown");
        const QStringList cells{record.value("started").toString(),req.value("goal").toString(),req.value("mode").toString(),label,profilediff::display(record.value("elapsed_ms")),record.value("boot").toString(),id};
        const int r=table->rowCount(); table->insertRow(r); for(int c=0;c<cells.size();++c)table->setItem(r,c,new QTableWidgetItem(cells.at(c)));
    }
    TableFit::apply(table); table->setSortingEnabled(true); layout->addWidget(table,1);
    auto *detail=new QPlainTextEdit; detail->setReadOnly(true); layout->addWidget(detail,1);
    connect(table,&QTableWidget::itemSelectionChanged,&dlg,[table,detail,byId] {
        const int r=table->currentRow(); if(r<0 || !table->item(r,6)) {detail->clear();return;}
        detail->setPlainText(profilediff::display(byId.value(table->item(r,6)->text())));
    });
    connect(filter,&QLineEdit::textChanged,&dlg,[table,detail](const QString &q){
        table->clearSelection(); detail->clear();
        for(int r=0;r<table->rowCount();++r){bool match=q.isEmpty();for(int c=0;c<table->columnCount();++c)match|=table->item(r,c)->text().contains(q,Qt::CaseInsensitive);table->setRowHidden(r,!match);}
    });
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);
    auto *compare=buttons->addButton(tr("Compare Solver Reports…"),QDialogButtonBox::ActionRole); compare->setEnabled(names.size()>=2);
    connect(compare,&QPushButton::clicked,&dlg,[&dlg,names,byId] {
        profilediff::show(&dlg,names,[&byId](const QString &id)->std::optional<QJsonObject>{
            const auto record=byId.value(id); const auto report=record.value("report").toObject();
            const auto outcome=record.value("outcome").toString();
            if((outcome!="staged" && outcome!="explore_only" && outcome!="draft_changed" && outcome!="context_changed") || report.isEmpty() || !report.value("ok").toBool() || !report.value("preset").isObject()) return std::nullopt;
            auto request=record.value("request").toObject(); request.remove("progress_run_id");
            QJsonObject comparable{{"request",request},{"boot",record.value("boot")}};
            for(const char *k:{"preset","weights","profile","prefit_context","calibration_evidence","predicted","constraints","decisions","skipped"}) if(report.contains(QLatin1String(k))) comparable.insert(QLatin1String(k),report.value(QLatin1String(k)));
            return comparable;
        });
    });
    connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); layout->addWidget(buttons); dlg.exec();
}

static QString tuneReceiptLabel(const QJsonObject &o) {
    using tunereceipt::Status;
    switch (tunejournal::status(o)) {
    case Status::Failed: return QCoreApplication::translate("OptimizeTab", "Reported failure");
    case Status::Partial: return QCoreApplication::translate("OptimizeTab", "Partial result");
    case Status::Skipped: return QCoreApplication::translate("OptimizeTab", "Skipped");
    case Status::Unverified: return QCoreApplication::translate("OptimizeTab", "Not fully verified");
    case Status::Mismatch: return QCoreApplication::translate("OptimizeTab", "Readback mismatch");
    case Status::Match: return QCoreApplication::translate("OptimizeTab", "Checked values matched at helper readback");
    default: return QCoreApplication::translate("OptimizeTab", "Unknown");
    }
}

void OptimizeTab::showTransactionJournal() {
    QDialog dialog(this); dialog.setObjectName(QStringLiteral("optimizationTransactionJournal")); dialog.setWindowTitle(tr("Optimization Transaction Journal")); dialog.resize(1050, 620);
    auto *layout = new QVBoxLayout(&dialog);
    auto *note = new QLabel(tr("Local historical evidence only. Pending records have no recorded reply. A helper readback is not proof of the current state. Restore summaries without per-key receipts are unverified. Up to 100 transactions are retained (4 MiB limit); unresolved records are not evicted."));
    note->setWordWrap(true); layout->addWidget(note);
    const auto path = tuneJournalPath();
    const std::optional<QJsonArray> data = path.isEmpty() ? std::optional<QJsonArray>{} : tunejournal::read(path);
    if (!data) { note->setText(tr("The journal is unreadable or invalid; it has not been overwritten.")); }
    auto *filter = new QLineEdit; filter->setPlaceholderText(tr("Filter transaction ID, operation, setting or result…")); layout->addWidget(filter);
    auto *table = new QTableWidget(0, 9);
    table->setHorizontalHeaderLabels({tr("Transaction"),tr("Time"),tr("Operation"),tr("Setting"),tr("Requested"),tr("Result"),tr("Helper reply"),tr("Boot ID"),tr("Helper receipt")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto add = [&](const QJsonObject &tx, const QString &key, const QJsonValue &requested, const QJsonObject &receipt, const QString &result) {
        QString operation = tx.value("op").toString();
        if (tx.contains("preset")) operation += " · " + tx.value("preset").toString();
        if (tx.value("failure_stage") == "restore_previous") operation += tr(" · original settings blocked the switch");
        if (tx.contains("rolled_back")) operation += tx.value("rolled_back").toBool() ? tr(" · rolled back") : tr(" · rollback incomplete");
        const QStringList cells{tx.value("id").toString(), tx.value("started").toString(), operation,key,
            requested.isUndefined() || requested.isNull() ? QStringLiteral("—") : tuningview::valueText(requested), result, tx.value("reply").toString(), tx.value("boot").toString(),
            profilediff::display(receipt)};
        const int row = table->rowCount(); table->insertRow(row);
        for (int c = 0; c < cells.size(); ++c) {
            auto *item = new QTableWidgetItem(cells.at(c));
            item->setToolTip(cells.at(c).toHtmlEscaped());
            table->setItem(row, c, item);
        }
    };
    if (data) for (qsizetype i = data->size(); i > 0; --i) {
        const auto tx = data->at(i-1).toObject(); const auto requested = tx.value("requested").toObject();
        const auto reply = tx.value("reply").toString();
        const auto receipts = tx.value("receipts").toArray(); QSet<QString> reported;
        for (const auto &v : receipts) {
            const auto o = v.toObject(); const auto key = o.value("key").toString();
            if (!key.isEmpty()) reported.insert(key);
            add(tx,key,requested.value(key),o,key.isEmpty() ? tr("Aggregate receipt; per-key result unknown") : tuneReceiptLabel(o));
        }
        const auto unknown = reply == QStringLiteral("pending") ? tr("Pending / interrupted") : tr("No per-key receipt");
        for (auto it = requested.constBegin(); it != requested.constEnd(); ++it)
            if (!reported.contains(it.key())) add(tx,it.key(),it.value(),{},unknown);
        if (receipts.isEmpty() && requested.isEmpty()) add(tx,{},QJsonValue(),{},unknown);
    }
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive); table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, 230); table->setColumnWidth(1, 175); table->setColumnWidth(3, 170);
    table->setSortingEnabled(true); layout->addWidget(table,1);
    connect(filter,&QLineEdit::textChanged,table,[table](const QString &q) {
        for (int r=0;r<table->rowCount();++r) { bool match=q.isEmpty(); for (int c=0;c<table->columnCount();++c) match |= table->item(r,c)->text().contains(q,Qt::CaseInsensitive); table->setRowHidden(r,!match); }
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject); layout->addWidget(buttons);
    dialog.exec();
}

void OptimizeTab::sourceWorkspace() {
    buildAllRows();  // reads or sets the editors of rows on any page
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("optimizationSourcesConflicts")); dlg.setWindowTitle(tr("Optimization Sources & Conflicts")); dlg.resize(1040, 650);
    auto *layout = new QVBoxLayout(&dlg);
    auto *note = new QLabel(tr("Snapshot of the last helper report and current draft. Saved originals show Centurion ownership history, not proof of the current writer. Running services are candidates only.")); note->setWordWrap(true); note->setTextFormat(Qt::PlainText); layout->addWidget(note);
    auto *tabs = new QTabWidget; layout->addWidget(tabs, 1);
    auto *page = new QWidget; auto *v = new QVBoxLayout(page);
    auto *search = new QLineEdit; search->setPlaceholderText(tr("Filter setting keys and sources…")); v->addWidget(search);
    auto *table = new QTableWidget(0, 7); table->setHorizontalHeaderLabels({tr("Setting"),tr("Live"),tr("Boot preset"),tr("Draft"),tr("Readback quality"),tr("Recorded ownership"),tr("Policy conflict / coverage")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers); table->setSelectionBehavior(QAbstractItemView::SelectRows);
    const auto saved = boot_.value("values").toObject(); const auto owned = state_.value("keys").toArray(); const auto tlp = state_.value("tlp_originals").toArray();
    for (const Row &r : rows_) {
        QStringList owner;
        if (owned.contains(r.key)) owner << tr("Centurion saved original");
        if (tlp.contains(r.key)) owner << tr("TLP candidate at capture (not verified)");
        if (saved.contains(r.key)) owner << tr("Boot configuration");
        const QString unknown = tr("Unknown");
        const QString quality = readbackQuality(r);
        QStringList policy; if (!r.conflict.isEmpty()) policy << r.conflict; if (!r.shadowedBy.isEmpty()) policy << tr("Covered by %1").arg(r.shadowedBy);
        const QStringList cells{r.key, r.current.isEmpty() ? unknown : r.current, saved.contains(r.key) ? tuningview::valueText(saved.value(r.key)) : tr("Not saved"), r.include ? editorValue(r) : unknown, quality, owner.isEmpty() ? unknown : owner.join(QStringLiteral(" · ")), policy.join(QStringLiteral(" · "))};
        const int n = table->rowCount(); table->insertRow(n);
        for (int c = 0; c < cells.size(); ++c) table->setItem(n, c, new QTableWidgetItem(cells.at(c)));
    }
    TableFit::apply(table); table->setSortingEnabled(true); v->addWidget(table, 1); tabs->addTab(page, tr("Setting sources"));
    connect(search, &QLineEdit::textChanged, table, [table](const QString &q) { for (int r = 0; r < table->rowCount(); ++r) { bool match = q.isEmpty(); for (int c = 0; c < table->columnCount(); ++c) match |= table->item(r,c)->text().contains(q, Qt::CaseInsensitive); table->setRowHidden(r, !match); } });
    auto *relations = new QTableWidget(0, 3); relations->setHorizontalHeaderLabels({tr("Covering setting"),tr("Required value"),tr("Covered setting")}); relations->setEditTriggers(QAbstractItemView::NoEditTriggers);
    for (const auto &entry : shadows_) {
        const auto o = entry.toObject(); for (const auto &key : o.value("keys").toArray()) {
            int r = relations->rowCount(); relations->insertRow(r); const QStringList cells{o.value("global").toString(),o.value("when").isString() ? o.value("when").toString() : tr("Any value"),key.toString()};
            for (int c = 0; c < cells.size(); ++c) relations->setItem(r,c,new QTableWidgetItem(cells.at(c)));
        }
    }
    TableFit::apply(relations); tabs->addTab(relations,tr("Coverage rules"));
    auto *conflicts = new QPlainTextEdit; conflicts->setReadOnly(true); QStringList lines;
    for (const auto &entry : reportedConflicts_) { const auto o = entry.toObject(); lines << o.value("kind").toString() + QStringLiteral(": ") + o.value("message").toString(); }
    if (lines.isEmpty()) lines << tr("No conflict messages in the last response; this does not prove there are no conflicts.");
    if (!reportedDrift_.isEmpty()) { lines << QString() << tr("Last observed drift:") << reportedDrift_; if (!reportedDriftCandidates_.isEmpty()) lines << tr("Possible competing services: %1").arg(reportedDriftCandidates_); }
    conflicts->setPlainText(lines.join(QLatin1Char('\n'))); tabs->addTab(conflicts,tr("Conflict & drift").replace(QLatin1Char('&'), QStringLiteral("&&")));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *semantic = buttons->addButton(tr("Live / Boot / Preset Diff…"),QDialogButtonBox::ActionRole);
    connect(semantic,&QPushButton::clicked,this,&OptimizeTab::showSemanticDiff);
    auto *journal = buttons->addButton(tr("Transaction Journal…"),QDialogButtonBox::ActionRole);
    connect(journal,&QPushButton::clicked,this,&OptimizeTab::showTransactionJournal);
    connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); layout->addWidget(buttons); dlg.exec();
}

void OptimizeTab::showSemanticDiff() {
    buildAllRows();  // reads or sets the editors of rows on any page
    using namespace tuningsemantic;
    // Freeze all values, including the editor's checked subset. No refresh or
    // writes are initiated by viewing, changing filters, or comparing presets.
    struct Entry { Kind kind=Kind::Unknown; QString live; bool readable=false; bool available=false; QString draft; bool checked=false; QString coverage; };
    QMap<QString,Entry> entries;
    for(const auto &r:rows_) {
        auto kind=r.kind=="int"?Kind::Integer:r.kind=="bool"?Kind::Boolean:r.kind=="choice"?Kind::Choice:Kind::Unknown;
        entries.insert(r.key,Entry{kind,r.current,!readbackStale_ && !r.cached && r.available && !r.current.isEmpty(),r.available,editorValue(r),r.include && r.include->isChecked(),r.shadowedBy});
    }
    const auto boot=boot_.value("values").toObject(); const bool bootReadable=!readbackStale_;
    const auto topology=topology_;
    const auto normalizeRole=[topology](const QString &v){ if(v=="cache" || v=="frequency"){const int i=topology.value(v=="cache"?"cache_ccd":"frequency_ccd").toInt(-1);if(i>=0)return QStringLiteral("ccd%1").arg(i);}return v;};
    const auto names=presetNames(); QMap<QString,QJsonObject> presets;
    for(const auto &name:names) { const auto p=presetObject(name); if(p.value("values").isObject()) presets.insert(name,p.value("values").toObject()); }
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("optimizationPresetDiff")); dlg.setWindowTitle(tr("Live / Boot / Preset Diff")); dlg.resize(1120,650);
    auto *layout=new QVBoxLayout(&dlg);
    auto *hint=new QLabel(tr("Frozen last helper snapshot, saved boot configuration and checked draft only. Missing values do not mean reset; stale live values cannot prove a match. This view cannot apply or merge settings.")); hint->setWordWrap(true); layout->addWidget(hint);
    auto *controls=new QHBoxLayout; auto *preset=new QComboBox;
    for (const QString &name : presets.keys()) preset->addItem(presetDisplayName(name), name);
    if (const int index = preset->findData(loadedPreset_); index >= 0) preset->setCurrentIndex(index);
    auto *filter=new QLineEdit; filter->setPlaceholderText(tr("Filter keys or values…"));
    auto *different=new QCheckBox(tr("Hide verified equal rows")); auto *checked=new QCheckBox(tr("Checked draft only"));
    controls->addWidget(preset,1);controls->addWidget(filter,2);controls->addWidget(different);controls->addWidget(checked);layout->addLayout(controls);
    auto *table=new QTableWidget(0,9);table->setHorizontalHeaderLabels({tr("Setting"),tr("Live"),tr("Boot preset"),tr("Selected preset"),tr("Checked draft"),tr("Live / Boot"),tr("Live / Preset"),tr("Boot / Preset"),tr("Scope / Coverage")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setSelectionBehavior(QAbstractItemView::SelectRows);table->horizontalHeader()->setSectionsMovable(true);table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);table->horizontalHeader()->setStretchLastSection(true);layout->addWidget(table,1);
    auto *summary=new QLabel;layout->addWidget(summary);
    const auto relation=[](Relation r){switch(r){case Relation::Equal:return tr("Match");case Relation::Different:return tr("Different");case Relation::LeftMissing:return tr("Left missing");case Relation::RightMissing:return tr("Right missing");case Relation::BothMissing:return tr("Both missing");case Relation::Invalid:return tr("Invalid value");default:return tr("Unknown");}};
    // JSON integers are converted losslessly by Qt, never through double or QVariant rounding.
    const auto text=[](const QJsonValue &v){ if(v.isString())return v.toString(); if(v.isDouble() && v.toInteger(0)==v.toInteger(1))return QString::number(v.toInteger());return QString(); };
    const auto refill=[=] {
        table->setSortingEnabled(false);table->setRowCount(0);
        const bool hasPreset=preset->currentIndex()>=0;const auto values=presets.value(preset->currentData().toString());
        QSet<QString> keys;for(auto it=entries.cbegin();it!=entries.cend();++it)keys.insert(it.key());for(const auto &k:boot.keys())keys.insert(k);for(const auto &k:values.keys())keys.insert(k);
        auto sorted=keys.values();std::sort(sorted.begin(),sorted.end());int total=0,shown=0;
        for(const auto &key:sorted) {
            const auto e=entries.value(key); if(checked->isChecked() && !e.checked)continue;
            auto lv=e.live,bv=text(boot.value(key)),pv=text(values.value(key));
            if(ccdRole(key)){lv=normalizeRole(lv);bv=normalizeRole(bv);pv=normalizeRole(pv);}
            const auto a=lv.toUtf8(),b=bv.toUtf8(),c=pv.toUtf8();
            const auto roleKnown=[&key](const QString &v){return !ccdRole(key) || (v!=QStringLiteral("cache") && v!=QStringLiteral("frequency"));};
            const Value live{entries.contains(key),e.readable && roleKnown(lv),std::string_view(a.constData(),std::size_t(a.size()))};
            const Value bootV{boot.contains(key),bootReadable && roleKnown(bv),std::string_view(b.constData(),std::size_t(b.size()))};
            const Value presetV{values.contains(key),hasPreset && roleKnown(pv),std::string_view(c.constData(),std::size_t(c.size()))};
            const auto lb=bootReadable?compare(e.kind,live,bootV):Relation::Unknown;
            const auto lp=hasPreset?compare(e.kind,live,presetV):Relation::Unknown;
            const auto bp=bootReadable && hasPreset?compare(e.kind,bootV,presetV):Relation::Unknown;
            ++total;
            if(different->isChecked() && lb==Relation::Equal && lp==Relation::Equal && bp==Relation::Equal)continue;
            const QStringList cells{key,entries.contains(key)?(e.readable?e.live:tr("Unknown")):tr("Unavailable"),boot.contains(key)?profilediff::display(boot.value(key)):bootReadable?tr("Not saved"):tr("Unknown"),values.contains(key)?profilediff::display(values.value(key)):hasPreset?tr("Not specified"):tr("Unknown"),e.checked?e.draft:tr("Not checked"),relation(lb),relation(lp),relation(bp),!e.available?tr("Unavailable"):e.coverage.isEmpty()?tr("Available"):tr("Covered by %1").arg(e.coverage)};
            bool match=filter->text().isEmpty();for(const auto &cell:cells)match|=cell.contains(filter->text(),Qt::CaseInsensitive);if(!match)continue;
            const int r=table->rowCount();table->insertRow(r);++shown;for(int i=0;i<cells.size();++i){auto *item=new QTableWidgetItem(cells.at(i));item->setToolTip(cells.at(i));table->setItem(r,i,item);}
        }
        table->setSortingEnabled(true);summary->setText(tr("%1 of %2 setting keys shown.").arg(shown).arg(total));
    };
    connect(preset,&QComboBox::currentIndexChanged,&dlg,refill);connect(filter,&QLineEdit::textChanged,&dlg,refill);connect(different,&QCheckBox::toggled,&dlg,refill);connect(checked,&QCheckBox::toggled,&dlg,refill);refill();
    const auto stateKey=workspace::key(theme::experimentalEnabled(),QStringLiteral("optimization/semantic-diff"));const auto state=workspace::read(stateKey);
    auto *header=table->horizontalHeader();const int count=table->columnCount();const auto order=workspace::integers(state.value("order")),widths=workspace::integers(state.value("widths"));
    if(workspacefields::permutation(order,count))for(int i=0;i<count;++i)header->moveSection(header->visualIndex(order[i]),i);
    // Names and values whole at first; a very long value stops at a third of the window. The last column takes what is left.
    const auto ownWidths=[=]{table->resizeColumnsToContents();for(int i=0;i<count;++i)table->setColumnWidth(i,std::max(header->sectionSizeHint(i),std::min(table->columnWidth(i),360)));};
    if(workspacefields::widths(widths,count,header->minimumSectionSize()))for(int i=0;i<count;++i)table->setColumnWidth(i,widths[i]);else ownWidths();
    const auto optionalColumn=[](int i){return (i>=1 && i<=4)||i==8;};
    const auto hidden=state.value("hidden").toArray();if(hidden.size()==count)for(int i=1;i<count;++i)if(optionalColumn(i)&&hidden.at(i).isBool())table->setColumnHidden(i,hidden.at(i).toBool());
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);auto *columnButton=buttons->addButton(tr("Columns"),QDialogButtonBox::ActionRole);auto *menu=new QMenu(columnButton);
    QList<QAction*> columnActions;
    for(int i=1;i<count;++i){if(!optionalColumn(i))continue;auto *action=menu->addAction(table->horizontalHeaderItem(i)->text());columnActions<<action;action->setCheckable(true);action->setChecked(!table->isColumnHidden(i));connect(action,&QAction::toggled,table,[table,i](bool on){table->setColumnHidden(i,!on);});}columnButton->setMenu(menu);
    menu->addSeparator();auto *reset=menu->addAction(tr("Reset columns"));connect(reset,&QAction::triggered,&dlg,[=]{for(auto *action:columnActions)action->setChecked(true);for(int i=0;i<count;++i){header->moveSection(header->visualIndex(i),i);}ownWidths();});
    connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);layout->addWidget(buttons);dlg.exec();
    if(!qEnvironmentVariableIsSet("CENTURION_PGO_TRAIN")){QJsonArray o,w,h;for(int i=0;i<count;++i){o.append(header->logicalIndex(i));w.append(table->isColumnHidden(i)?std::max(header->minimumSectionSize(),header->defaultSectionSize()):table->columnWidth(i));h.append(table->isColumnHidden(i));}workspace::write(stateKey,QJsonObject{{"order",o},{"widths",w},{"hidden",h}});}
}

void OptimizeTab::showFrametimePair() {
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("compareFrametimeLogs"));dlg.setWindowTitle(tr("Compare Frametime Logs"));dlg.resize(880,600);
    auto *layout=new QVBoxLayout(&dlg);
    auto *hint=new QLabel(tr("Select measured A and B logs from the same game, workload, resolution, graphics settings, kernel, firmware and power context. The tuning configuration may differ. This is a user-declared comparison, not a controlled experiment or model input."));hint->setWordWrap(true);layout->addWidget(hint);
    struct Capture {
        std::size_t accepted, rejected;
        std::optional<frametime::Stats> stats;
        QByteArray fileHash, sampleHash;
    };
    std::array<std::optional<Capture>,2> captures;
    std::array<QLabel*,2> descriptions{};
    auto *context=new QLineEdit;context->setMaxLength(512);context->setPlaceholderText(tr("Describe common game, workload, resolution, kernel and power context"));
    auto *configA=new QLineEdit;configA->setMaxLength(512);configA->setPlaceholderText(tr("A configuration / baseline"));
    auto *configB=new QLineEdit;configB->setMaxLength(512);configB->setPlaceholderText(tr("B configuration / candidate"));
    auto *same=new QCheckBox(tr("I confirm the recorded conditions are comparable except for the declared tuning change."));
    auto *result=new QTableWidget(0,4);result->setHorizontalHeaderLabels({tr("Metric"),tr("Reference A"),tr("Candidate B"),tr("B vs A (%)")});result->setEditTriggers(QAbstractItemView::NoEditTriggers);result->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    auto *status=new QLabel;status->setWordWrap(true);
    const auto refresh=[&] {
        result->setRowCount(0);
        const auto validContext=same->isChecked()&&!context->text().trimmed().isEmpty()&&!configA->text().trimmed().isEmpty()&&!configB->text().trimmed().isEmpty()&&configA->text().trimmed()!=configB->text().trimmed();
        std::optional<frametimepair::Comparison> comparison;
        if (validContext && captures[0] && captures[1]) {
            const auto &a = *captures[0], &b = *captures[1];
            if (a.stats && b.stats && a.fileHash != b.fileHash && a.sampleHash != b.sampleHash)
                comparison = frametimepair::compareStats(*a.stats, *b.stats);
        }
        const auto add=[&](const QString &metric,const QString &a,const QString &b,const QString &diff){int r=result->rowCount();result->insertRow(r);const QStringList cells{metric,a,b,diff};for(int c=0;c<cells.size();++c)result->setItem(r,c,new QTableWidgetItem(cells.at(c)));};
        const auto count=[&](int i,bool rejected){return captures[i]?QString::number(qulonglong(rejected?captures[i]->rejected:captures[i]->accepted)):tr("Unknown");};
        add(tr("Accepted samples"),count(0,false),count(1,false),tr("Not applicable"));add(tr("Rejected samples"),count(0,true),count(1,true),tr("Not applicable"));
        if(!comparison){status->setText(tr("No paired delta. Two distinct logs, at least 300 valid samples each, no more than 5% rejected samples, distinct configuration labels and a confirmed common context are required."));return;}
        const auto &a=comparison->a,&b=comparison->b;
        const auto metric=[&](const QString &label,double x,double y,int i){add(label,QString::number(x,'f',3),QString::number(y,'f',3),QString::number(comparison->delta[i],'f',2));};
        metric(tr("Mean frametime (ms)"),a.mean,b.mean,0);metric(tr("P50 (ms)"),a.p50,b.p50,1);metric(tr("P95 (ms)"),a.p95,b.p95,2);metric(tr("P99 (ms)"),a.p99,b.p99,3);metric(tr("FPS (1000 / mean ms)"),a.fps,b.fps,4);
        QString verdict;
        switch(frametimepair::direction(*comparison)){
        case frametimepair::Direction::MeanBetterTailWorse: verdict=tr("Average frame time improved (%1 %), but P99 got worse (%2 %): more stutter despite the higher average speed. ").arg(comparison->delta[0],0,'f',1).arg(comparison->delta[3],0,'f',1); break;
        case frametimepair::Direction::MeanWorseTailBetter: verdict=tr("Average frame time got worse (%1 %), but P99 improved (%2 %): fewer stutters at a lower average speed. ").arg(comparison->delta[0],0,'f',1).arg(comparison->delta[3],0,'f',1); break;
        default: break;
        }
        status->setText(verdict+tr("Descriptive differences only. Negative frametime and positive FPS changes indicate lower observed frame times. Repeated controlled runs are required to assess variability or causation. No data has been written to calibration."));
    };
    for(int i=0;i<2;++i){auto *row=new QHBoxLayout;auto *pick=new QPushButton(i==0?tr("Select Reference A…"):tr("Select Candidate B…"));descriptions[i]=new QLabel(tr("No log selected"));descriptions[i]->setTextFormat(Qt::PlainText);descriptions[i]->setWordWrap(true);row->addWidget(pick);row->addWidget(descriptions[i],1);layout->addLayout(row);
        connect(pick,&QPushButton::clicked,&dlg,[&,i]{const auto path=QFileDialog::getOpenFileName(&dlg,tr("Open frametime log"),QDir::homePath(),tr("Frametime logs (*.csv *.txt);;All files (*)"));if(path.isEmpty())return;
            captures[i].reset();same->setChecked(false);descriptions[i]->setText(tr("No log selected"));
            QFile f(path);constexpr qint64 cap=16LL<<20;if(!QFileInfo(path).isFile()||!f.open(QIODevice::ReadOnly)||f.size()>cap){refresh();return;}
            auto bytes=f.read(cap+1);if(bytes.size()>cap||f.error()!=QFileDevice::NoError){refresh();return;}
            auto log = frametime::parse(std::string_view(bytes.constData(), std::size_t(bytes.size())));
            const auto hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
            bytes.clear();
            Capture capture{log.ms.size(), log.rejected, {}, hash, {}};
            if (frametimepair::eligible(log)) {
                // Hash the ordered positive finite samples before stats sorts them.
                const QByteArrayView samples(reinterpret_cast<const char *>(log.ms.data()),
                                             qsizetype(log.ms.size() * sizeof(double)));
                capture.sampleHash = QCryptographicHash::hash(samples, QCryptographicHash::Sha256);
                capture.stats = frametime::stats(std::move(log.ms));
            }
            captures[i] = std::move(capture);
            descriptions[i]->setText(QFileInfo(path).fileName() + QStringLiteral(" · SHA-256 ") + QString::fromLatin1(hash));
            refresh();
        });
    }
    layout->addWidget(context);layout->addWidget(configA);layout->addWidget(configB);layout->addWidget(same);layout->addWidget(result,1);layout->addWidget(status);
    for(auto *edit:{context,configA,configB})connect(edit,&QLineEdit::textChanged,&dlg,[&]{same->setChecked(false);refresh();});
    connect(same,&QCheckBox::toggled,&dlg,refresh);refresh();
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);layout->addWidget(buttons);connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);dlg.exec();
}
