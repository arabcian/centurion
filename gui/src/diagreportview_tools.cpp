// What the report view offers for a whole report: the export with its preview, the archive and the relationships.
#include "diagnostichistorystore.h"
#include "diagnostichistoryview.h"
#include "diagreporttools.h"
#include "diagreportview.h"
#include "diagsources.h"
#include "i18n.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>

using diag::Level;
using diagtools::text;

void DiagReportView::previewExport() {
    if (!hasReport_) return;
    QDialog dlg(this);
    dlg.setObjectName(QStringLiteral("diagnosticExportPreview"));
    dlg.setWindowTitle(tr("Export preview"));
    auto *layout = new QVBoxLayout(&dlg);
    layout->addWidget(text(tr("Reports may contain private data. Automatic redaction is best effort only. Review and edit the preview before sharing.")));
    const diag::Report captured = report_;
    auto *raw = new QPlainTextEdit;
    const QString captureTime = capturedAt_, captureBoot = captureBoot_;
    auto *selection = new QTreeWidget; selection->setHeaderHidden(true);
    selection->setMaximumHeight(fontMetrics().height() * 9);
    auto add = [](QTreeWidgetItem *parent, const QString &label) {
        auto *item = new QTreeWidgetItem(parent, {label});
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(0, Qt::Checked); return item;
    };
    auto *findings = new QTreeWidgetItem(selection, {tr("Findings")});
    findings->setFlags(findings->flags() | Qt::ItemIsAutoTristate | Qt::ItemIsUserCheckable);
    for (const auto &f : captured.findings) {
        auto *item=add(findings,f.title);
        item->setFlags(item->flags()|Qt::ItemIsAutoTristate);
        add(item,tr("Finding title (required with detail or action)"));
        if(!f.detail.isEmpty()) add(item,tr("Finding detail"));
        if(!f.action.isEmpty()) add(item,tr("Suggested action"));
    }
    auto *tables = new QTreeWidgetItem(selection, {tr("Tables")});
    tables->setFlags(tables->flags() | Qt::ItemIsAutoTristate | Qt::ItemIsUserCheckable);
    findings->setCheckState(0, Qt::Checked);
    for (qsizetype tableIndex = 0; tableIndex < captured.tables.size(); ++tableIndex) {
        const auto &t = captured.tables.at(tableIndex);
        auto *item=add(tables,t.title);
        item->setFlags(item->flags()|Qt::ItemIsAutoTristate);
        auto *columns=add(item,tr("Columns"));columns->setFlags(columns->flags()|Qt::ItemIsAutoTristate);
        int width=int(t.headers.size());for(const auto &row:t.rows)width=qMax(width,int(row.size()));
        for(int c=0;c<width;++c)add(columns,t.headers.value(c,tr("Column %1").arg(c+1)));
        auto *rows=add(item,tr("Rows"));rows->setFlags(rows->flags()|Qt::ItemIsAutoTristate);
        for (qsizetype r = 0; r < t.rows.size(); ++r) {
            const auto &values = t.rows.at(r);
            auto *row = add(rows, tr("Row %1: %2").arg(r + 1).arg(values.join(QStringLiteral(" · ")).left(160)));
            if (values.isEmpty()) continue;
            row->setData(0, Qt::UserRole, tableIndex);
            row->setData(0, Qt::UserRole + 1, r);
            row->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        }
        if (!t.note.isEmpty()) add(item,tr("Table note"));
        if (t.privateBinary) {item->setCheckState(0,Qt::Unchecked);item->setToolTip(0,tr("Contains binary identifiers; redaction cannot guarantee privacy."));}
    }
    connect(selection, &QTreeWidget::itemExpanded, &dlg, [=](QTreeWidgetItem *row) {
        const auto tableIndex = row->data(0, Qt::UserRole);
        if (!tableIndex.isValid() || row->childCount()) return;
        const auto &table = captured.tables.at(tableIndex.toLongLong());
        const auto &values = table.rows.at(row->data(0, Qt::UserRole + 1).toLongLong());
        const QSignalBlocker blocker(selection);
        const auto checked = row->checkState(0);
        for (qsizetype c = 0; c < values.size(); ++c) {
            auto *cell = add(row, table.headers.value(c, tr("Column %1").arg(c + 1)));
            cell->setCheckState(0, checked);
        }
        row->setFlags(row->flags() | Qt::ItemIsAutoTristate);
    });
    auto *context = new QTreeWidgetItem(selection,{tr("Report context and limits")});
    context->setFlags(context->flags()|Qt::ItemIsAutoTristate|Qt::ItemIsUserCheckable);
    auto *about = add(context,tr("Report description"));
    if(captured.about.isEmpty()) about->setDisabled(true);
    auto *limits = add(context,tr("Source limitations")); limits->setFlags(limits->flags()|Qt::ItemIsAutoTristate);
    for(const auto &limit:captured.limits) add(limits,limit);
    context->setCheckState(0,Qt::Checked);
    layout->addWidget(text(tr("Expand a table row to select its individual cells.")));
    layout->addWidget(selection);
    auto *includeRaw = new QCheckBox(tr("Include technical details")); includeRaw->setChecked(false);
    auto *redact = new QCheckBox(tr("Redact detected private data")); redact->setChecked(true);
    layout->addWidget(includeRaw); layout->addWidget(redact);
    auto *binary = new QCheckBox(tr("Allow selected private binary tables")); layout->addWidget(binary);
    auto *metadata=new QCheckBox(tr("Include capture time"));layout->addWidget(metadata);
    auto *bootMetadata=new QCheckBox(tr("Include capture boot identity"));layout->addWidget(bootMetadata);
    auto *privacyWarning=text(QString(),"muted"); layout->addWidget(privacyWarning);
    auto updatePrivacyWarning=[=]{
        QStringList warnings;
        if(includeRaw->isChecked()) warnings << tr("Technical details can contain unrecognized identifiers. Inspect them manually before sharing.");
        if(binary->isChecked()) warnings << tr("Binary tables may expose identifiers even when automatic redaction is enabled.");
        if(!redact->isChecked()) warnings << tr("Automatic redaction is disabled.");
        privacyWarning->setText(warnings.join(QLatin1Char('\n'))); privacyWarning->setVisible(!warnings.isEmpty());
    };
    connect(includeRaw,&QCheckBox::toggled,&dlg,updatePrivacyWarning);
    connect(binary,&QCheckBox::toggled,&dlg,updatePrivacyWarning);
    connect(redact,&QCheckBox::toggled,&dlg,updatePrivacyWarning); updatePrivacyWarning();
    auto *hashLabel=text(QString(),"muted"); layout->addWidget(hashLabel);
    auto *regenerate = new QPushButton(tr("Regenerate preview (replaces edits)")); layout->addWidget(regenerate);
    auto refresh = [=] {
        auto selected = captured;
        selected.findings.clear(); selected.tables.clear(); selected.limits.clear();
        if(about->checkState(0)!=Qt::Checked) selected.about.clear();
        for(int i=0;i<limits->childCount();++i) if(limits->child(i)->checkState(0)==Qt::Checked) selected.limits<<captured.limits.at(i);
        int excludedFindingFields=0;
        for (int i = 0; i < findings->childCount(); ++i) {
            const auto *item=findings->child(i);
            if(item->checkState(0)==Qt::Unchecked) continue;
            auto f=captured.findings.at(i);
            int c=1;
            // Title is the context for selected detail/action; never export an
            // orphan finding. The title checkbox only controls an otherwise empty finding.
            const bool titleSelected=item->child(0)->checkState(0)==Qt::Checked;
            if(!f.detail.isEmpty() && item->child(c++)->checkState(0)!=Qt::Checked){f.detail.clear();++excludedFindingFields;}
            if(!f.action.isEmpty() && item->child(c)->checkState(0)!=Qt::Checked){f.action.clear();++excludedFindingFields;}
            if(titleSelected || !f.detail.isEmpty() || !f.action.isEmpty()) selected.findings<<f;
        }
        int excludedRows=0,excludedColumns=0,excludedTables=0,excludedNotes=0,excludedCells=0;
        for (int i=0;i<tables->childCount();++i) {
            const auto *item=tables->child(i);const auto &source=captured.tables.at(i);
            if(item->checkState(0)==Qt::Unchecked || (source.privateBinary && !binary->isChecked())){++excludedTables;continue;}
            const auto *cols=item->child(0),*rows=item->child(1);
            diag::Table t=source;t.headers.clear();t.rows.clear();t.levels.clear();t.parents.clear();t.rowKeys.clear();
            t.privateColumns.clear();
            if(item->childCount()>2 && item->child(2)->checkState(0)!=Qt::Checked){t.note.clear();++excludedNotes;}
            QList<int> included;
            for (int c = 0; c < cols->childCount(); ++c) {
                if (cols->child(c)->checkState(0) != Qt::Checked) { ++excludedColumns; continue; }
                if (source.privateColumns.contains(c)) t.privateColumns << int(t.headers.size());
                included << c;
                t.headers << source.headers.value(c);
            }
            if(included.isEmpty()){++excludedTables;continue;}
            for (int r = 0; r < rows->childCount(); ++r) {
                const auto *row = rows->child(r);
                if (row->checkState(0) == Qt::Unchecked) { ++excludedRows; continue; }
                QStringList cells;
                bool selectedCell = false;
                for (int c : included) {
                    const auto *field = row->child(c);
                    if (field && field->checkState(0) == Qt::Unchecked) {
                        cells << QString();
                        ++excludedCells;
                    } else {
                        cells << source.rows.at(r).value(c);
                        selectedCell |= c < source.rows.at(r).size();
                    }
                }
                if (selectedCell) t.add(cells, source.levels.value(r, Level::Info));
                else ++excludedRows;
            }
            selected.tables<<t;
        }
        if (!includeRaw->isChecked()) selected.raw.clear();
        if (redact->isChecked()) diag::redactPrivateFields(selected);
        QString result = tr("Verdict refers to the complete original report; selected sections follow.") + QStringLiteral("\n")
            + tr("Excluded: %1 findings, %2 tables, %3 rows, %4 columns.").arg(captured.findings.size()-selected.findings.size()).arg(excludedTables).arg(excludedRows).arg(excludedColumns)+QStringLiteral("\n");
        result+=tr("Excluded: %1 finding details/actions, %2 table notes, %3 source limitations.").arg(excludedFindingFields).arg(excludedNotes).arg(captured.limits.size()-selected.limits.size())+QStringLiteral("\n");
        if (excludedCells) result += tr("Excluded table cells: %1.").arg(excludedCells) + QLatin1Char('\n');
        if(metadata->isChecked())result+=tr("Captured: %1").arg(captureTime)+QStringLiteral("\n");
        if(bootMetadata->isChecked())result+=tr("Capture boot: %1").arg(captureBoot)+QStringLiteral("\n");
        result+=QStringLiteral("\n")+selected.toTextWithVerdict(captured);
        if (redact->isChecked()) {
            // The known full capture ID can occur without its field label.
            if(QRegularExpression(QStringLiteral("^[0-9a-fA-F]{8}-(?:[0-9a-fA-F]{4}-){3}[0-9a-fA-F]{12}$")).match(captureBoot).hasMatch())
                result.replace(captureBoot,QStringLiteral("[redacted]"),Qt::CaseInsensitive);
            result = diag::redactPrivateText(result);
        }
        raw->setPlainText(result);
    };
    connect(regenerate, &QPushButton::clicked, &dlg, refresh);

    connect(raw,&QPlainTextEdit::textChanged,&dlg,[=]{hashLabel->setText(tr("Preview SHA-256: %1").arg(QString::fromLatin1(QCryptographicHash::hash(raw->toPlainText().toUtf8(),QCryptographicHash::Sha256).toHex())));});
    refresh();
    raw->setReadOnly(false);
    raw->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(raw, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *copy = buttons->addButton(tr("Copy preview"), QDialogButtonBox::ActionRole);
    connect(copy, &QPushButton::clicked, &dlg, [raw] { QApplication::clipboard()->setText(raw->toPlainText()); });
    auto *save = buttons->addButton(tr("Save preview…"), QDialogButtonBox::ActionRole);
    auto *pending = text(QString(), "muted"); layout->addWidget(pending);
    auto markPending = [=]{pending->setText(tr("Selection changed. Regenerate preview before exporting."));copy->setEnabled(false);save->setEnabled(false);};
    connect(selection, &QTreeWidget::itemChanged, &dlg, markPending);
    connect(includeRaw, &QCheckBox::toggled, &dlg, markPending);
    connect(redact, &QCheckBox::toggled, &dlg, markPending);
    connect(metadata, &QCheckBox::toggled, &dlg, markPending);
    connect(bootMetadata, &QCheckBox::toggled, &dlg, markPending);
    connect(binary, &QCheckBox::toggled, &dlg, markPending);
    connect(regenerate, &QPushButton::clicked, &dlg, [=]{pending->clear();copy->setEnabled(true);save->setEnabled(true);});
    connect(save, &QPushButton::clicked, &dlg, [&dlg, raw] {
        const auto bytes = raw->toPlainText().toUtf8();
        const auto path = QFileDialog::getSaveFileName(&dlg, tr("Save preview"), {}, tr("Text files (*.txt)")); if (path.isEmpty()) return;
        QSaveFile f(path); if (!f.open(QIODevice::WriteOnly) || !f.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner) || f.write(bytes) != bytes.size() || !f.commit()) QMessageBox::warning(&dlg, tr("Save preview"), f.errorString());
    });
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    layout->addWidget(buttons);
    dlg.resize(850, 600);
    dlg.exec();
}

void DiagReportView::archiveWorkspace() {
    if (!hasReport_ || report_.code.isEmpty()) return;
    const auto captured = diag::archiveSnapshot(report_);
    const QString capturedAt = capturedAt_, boot = captureBoot_, locale = i18n::effective();
    const auto dir = diagnostichistory::archiveDirectory();
    const auto code = captured.value(QStringLiteral("code")).toString();
    if (!QDir().mkpath(dir)) { QMessageBox::warning(this, tr("Diagnostic History"), tr("Could not create history directory.")); return; }
    const auto read = [&] { return diagnostichistory::readArchive(dir, code); };
    const auto write = [&](const QJsonArray &updated, QLockFile &lock) {
        using diagnostichistory::SaveArchive;
        const auto result = diagnostichistory::writeArchive(dir, code, updated);
        lock.unlock();
        if (result == SaveArchive::Saved) return true;
        QMessageBox::warning(this, tr("Diagnostic History"), result == SaveArchive::Full
            ? tr("History is full. Delete an old snapshot first.") : tr("Could not save diagnostic history."));
        return false;
    };
    auto entries = read();
    if (!entries) { QMessageBox::warning(this, tr("Diagnostic History"), tr("History is damaged or uses an unsupported schema; it has not been overwritten.")); return; }
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("diagnosticHistory")); dlg.setWindowTitle(tr("Diagnostic History")); dlg.resize(950, 600);
    auto *layout = new QVBoxLayout(&dlg);
    layout->addWidget(text(tr("Local, manually saved snapshots. Raw text and executable fixes are omitted; redaction is best effort. Up to 20 entries and 1 MiB per report, with 128 reports and 32 MiB overall. When full, existing snapshots are kept.")));
    auto *list = new QComboBox; layout->addWidget(list);
    auto *output = new QPlainTextEdit; output->setReadOnly(true); layout->addWidget(output, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *save = buttons->addButton(tr("Archive current snapshot"), QDialogButtonBox::ActionRole);
    auto *remove = buttons->addButton(tr("Delete selected snapshot"), QDialogButtonBox::DestructiveRole);
    auto *editNote = buttons->addButton(tr("Edit snapshot note…"), QDialogButtonBox::ActionRole);
    auto *exportArchive = buttons->addButton(tr("Export report archive…"), QDialogButtonBox::ActionRole);
    connect(exportArchive, &QPushButton::clicked, &dlg, [&] {
        const auto latest = read();
        if (!latest || latest->isEmpty()) {
            QMessageBox::information(&dlg, tr("Diagnostic History"), tr("No saved snapshots."));
            return;
        }
        const auto destination = QFileDialog::getSaveFileName(&dlg, tr("Export report archive"), {},
                                                              tr("JSON files (*.json)"));
        if (destination.isEmpty()) return;
        const QFileInfo outputFile(destination);
        if (outputFile.isSymLink() || QDir(outputFile.absolutePath()).canonicalPath() == QDir(dir).canonicalPath()) {
            QMessageBox::warning(&dlg, tr("Diagnostic History"), tr("Choose a location outside the diagnostic archive."));
            return;
        }
        const auto error = diagsrc::saveJson(destination, diagnostichistory::archiveObject(*latest));
        if (!error.isEmpty()) QMessageBox::warning(&dlg, tr("Diagnostic History"), error);
    });
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    auto render = [&] {
        const int i = list->currentIndex(); remove->setEnabled(i >= 0); editNote->setEnabled(i>=0);
        if (i < 0 || i >= entries->size()) { output->setPlainText(tr("No saved snapshots.")); return; }
        const auto entry = entries->at(i).toObject();
        if (entry.value(QStringLiteral("locale")).toString() != locale) { output->setPlainText(tr("Snapshot locale differs; translated field names cannot be compared reliably.")); return; }
        const auto diff = diag::archiveDiff(entry.value(QStringLiteral("snapshot")).toObject(), captured);
        output->setPlainText(tr("Stored capture: %1 · boot %2\nCurrent capture: %3 · boot %4\nRows are compared without order; changed rows appear as removed and added. A difference is not evidence of causation.\n\n")
            .arg(entry.value(QStringLiteral("time")).toString(), entry.value(QStringLiteral("boot")).toString(), capturedAt, boot)
            + (diff.isEmpty() ? tr("No structured differences.") : diff.join(QLatin1Char('\n')))
            + QStringLiteral("\n\n") + tr("Note: %1").arg(entry.value("note").toString()));
    };
    auto refill = [&](int preferredIndex, const QString &preferredId = {}) {
        const QSignalBlocker block(list); list->clear();
        for (const auto &v : *entries) {
            const auto e = v.toObject();
            list->addItem(e.value(QStringLiteral("time")).toString() + QStringLiteral(" · ") + e.value(QStringLiteral("boot")).toString(),
                          diagnostichistory::full(e.value(QStringLiteral("id")).toString()));
        }
        const int found = preferredId.isEmpty() ? -1 : list->findData(preferredId);
        list->setCurrentIndex(found >= 0 ? found : std::min(preferredIndex, list->count() - 1));
        render();
    };
    connect(list, &QComboBox::currentIndexChanged, &dlg, [&](int) { render(); });
    auto change = [&](bool adding) {
        const QString selected = list->currentData().toString();
        const int selectedIndex = list->currentIndex();
        if (!adding && (selected.isEmpty() || QMessageBox::question(&dlg, tr("Diagnostic History"), tr("Delete only this archived snapshot?")) != QMessageBox::Yes)) return;
        QLockFile lock(diagnostichistory::archiveLockPath(dir));
        if (!lock.tryLock(0)) { QMessageBox::warning(&dlg, tr("Diagnostic History"), tr("History is currently in use.")); return; }
        auto latest = read();
        if (!latest) { lock.unlock(); QMessageBox::warning(&dlg, tr("Diagnostic History"), tr("History changed or is damaged.")); return; }
        if (adding) {
            for(const auto &v:*latest) {
                const auto e=v.toObject();
                if(e.value("time").toString()==capturedAt && e.value("boot").toString()==boot && e.value("locale").toString()==locale && e.value("snapshot").toObject()==captured) {
                    lock.unlock(); entries = latest; refill(selectedIndex, selected);
                    QMessageBox::information(&dlg,tr("Diagnostic History"),tr("This capture is already archived."));return;
                }
            }
            if (latest->size() >= diagnostichistory::ArchiveEntriesPerReport) {
                lock.unlock(); entries = latest; refill(selectedIndex, selected);
                QMessageBox::information(&dlg, tr("Diagnostic History"), tr("History is full. Delete an old snapshot first.")); return;
            }
            latest->append(QJsonObject{{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"time", capturedAt}, {"boot", boot}, {"locale", locale}, {"snapshot", captured}});
        } else {
            const auto count = latest->size();
            for (qsizetype i = count; i > 0; --i)
                if (diagnostichistory::full(latest->at(i-1).toObject().value(QStringLiteral("id")).toString()) == selected) latest->removeAt(i-1);
            if (latest->size() == count) {
                lock.unlock();
                entries = latest;
                refill(selectedIndex);
                QMessageBox::information(&dlg, tr("Diagnostic History"), tr("This snapshot is no longer in the archive."));
                return;
            }
        }
        if (!write(*latest, lock)) return;
        entries = latest; refill(adding ? int(entries->size()) - 1 : selectedIndex);
    };
    connect(save, &QPushButton::clicked, &dlg, [&] { change(true); });
    connect(remove, &QPushButton::clicked, &dlg, [&] { change(false); });
    connect(editNote,&QPushButton::clicked,&dlg,[&]{
        const auto id=list->currentData().toString(); if(id.isEmpty()) return;
        const auto old=entries->at(list->currentIndex()).toObject().value("note").toString();
        bool ok=false;const auto note=QInputDialog::getMultiLineText(&dlg,tr("Diagnostic History"),tr("Local snapshot note (redaction is best effort)"),old,&ok);
        if(!ok) return;
        if(note.size()>4096) {QMessageBox::warning(&dlg,tr("Diagnostic History"),tr("Note exceeds 4096 characters."));return;}
        QLockFile lock(diagnostichistory::archiveLockPath(dir));
        if(!lock.tryLock(0)) {QMessageBox::warning(&dlg,tr("Diagnostic History"),tr("History is currently in use."));return;}
        auto latest=read();if(!latest) {lock.unlock();QMessageBox::warning(&dlg,tr("Diagnostic History"),tr("History changed or is damaged."));return;}
        for(qsizetype i=0;i<latest->size();++i) {
            auto e=latest->at(i).toObject(); if(diagnostichistory::full(e.value("id").toString())!=id) continue;
            if(e.value("note").toString()!=old) {
                lock.unlock(); entries=latest; refill(int(i), id);
                QMessageBox::warning(&dlg,tr("Diagnostic History"),tr("This note changed while you were editing it."));return;
            }
            e.insert("note",diag::redactPrivateText(note));latest->replace(i,e);
            if (!write(*latest, lock)) return;
            entries=latest;refill(int(i));return;
        }
        lock.unlock(); entries=latest; refill(list->currentIndex());
        QMessageBox::information(&dlg,tr("Diagnostic History"),tr("This snapshot is no longer in the archive."));
    });
    refill(int(entries->size()) - 1); dlg.exec();
}

void DiagReportView::evidenceWorkspace() {
    if (!hasReport_) return;
    // Only explicit containment and parent edges from this report. No correlation is inferred.
    auto captured = report_;
    diag::redactPrivateFields(captured);
    QDialog dlg(this); dlg.setObjectName(QStringLiteral("evidenceRelationships")); dlg.setWindowTitle(tr("Evidence Relationships")); dlg.resize(880, 580);
    auto *layout = new QVBoxLayout(&dlg);
    layout->addWidget(text(tr("Direct references in this captured report, not causal relationships. No new hardware scan is performed.")));
    auto *filter = new QLineEdit; filter->setPlaceholderText(tr("Filter evidence…")); layout->addWidget(filter);
    auto *split = new QSplitter(Qt::Horizontal);
    auto *tree = new QTreeWidget; tree->setHeaderLabels({tr("Evidence"), tr("Relationship")});
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch); tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    auto *detail = new QPlainTextEdit; detail->setReadOnly(true);
    split->addWidget(tree); split->addWidget(detail); split->setStretchFactor(0, 3); split->setStretchFactor(1, 2); layout->addWidget(split, 1);
    auto *root = new QTreeWidgetItem(tree, {captured.code + QStringLiteral(" · ") + captured.title, tr("Captured report")});
    root->setData(0, Qt::UserRole, diag::redactPrivateText(captured.about) + QStringLiteral("\n") + capturedAt_ + QStringLiteral("\n") + captureBoot_);
    int nodes = 1;
    constexpr int MaxNodes = 400;
    auto node = [&](QTreeWidgetItem *parent, const QString &label, const QString &edge, const QString &content) -> QTreeWidgetItem * {
        if (nodes >= MaxNodes) return nullptr;
        ++nodes; auto *item = new QTreeWidgetItem(parent, {diag::redactPrivateText(label).left(300), edge});
        item->setData(0, Qt::UserRole, diag::redactPrivateText(content).left(8192)); return item;
    };
    for (const auto &f : captured.findings) {
        if (!node(root, f.title, tr("Contains finding"), diag::levelName(f.level) + QStringLiteral("\n") + f.detail + QStringLiteral("\n") + f.action)) break;
    }
    for (const auto &t : captured.tables) {
        if (t.privateBinary) continue;
        auto *table = node(root, t.title, tr("Contains readings"), t.note);
        if (!table) break;
        QList<QTreeWidgetItem *> items;
        for (qsizetype i = 0; i < t.rows.size(); ++i) {
            const auto &cells = t.rows.at(i);
            const int parent = t.parents.value(i, -1);
            const bool linked = parent >= 0 && parent < items.size();
            QStringList fields;
            for (qsizetype c = 0; c < cells.size(); ++c) fields << t.headers.value(c) + QStringLiteral(": ") + cells.at(c);
            auto *entry = node(linked ? items.at(parent) : table, cells.value(0), linked ? tr("Reported parent") : tr("Contains row"), fields.join(QLatin1Char('\n')));
            if (!entry) break;
            items.append(entry);
        }
    }
    for (const auto &limit : captured.limits) if (!node(root, limit, tr("Evidence limit"), limit)) break;
    if (nodes >= MaxNodes) layout->addWidget(text(tr("Evidence display limited to 400 nodes. The full report is unchanged.")));
    connect(tree, &QTreeWidget::currentItemChanged, detail, [detail](QTreeWidgetItem *item, QTreeWidgetItem *) { detail->setPlainText(item ? item->data(0, Qt::UserRole).toString() : QString()); });
    connect(filter, &QLineEdit::textChanged, tree, [root](const QString &query) {
        const auto visit = [&](auto &&self, QTreeWidgetItem *item) -> bool {
            bool match = query.isEmpty() || item->text(0).contains(query, Qt::CaseInsensitive) || item->text(1).contains(query, Qt::CaseInsensitive) || item->data(0, Qt::UserRole).toString().contains(query, Qt::CaseInsensitive);
            for (int i = 0; i < item->childCount(); ++i) match |= self(self, item->child(i));
            item->setHidden(!match); if (match && !query.isEmpty()) item->setExpanded(true); return match;
        }; visit(visit, root);
    });
    root->setExpanded(true); tree->setCurrentItem(root);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject); layout->addWidget(buttons); dlg.exec();
}
