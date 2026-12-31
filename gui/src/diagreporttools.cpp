#include "diagreporttools.h"

#include "acpievents.h"
#include "charts.h"
#include "hierarchyviewmodel.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using diag::Level;

QLabel *diagtools::text(const QString &s, const char *tone) {
    auto *l = new QLabel(s);
    l->setWordWrap(true);
    l->setTextFormat(Qt::PlainText);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (tone) l->setProperty("tone", tone);
    return l;
}

// This dialog operates exclusively on a captured report. The model creates no
// per-row widgets and the filter never invokes a diagnostic or hardware read.
void diagtools::exploreHardware(QWidget *owner, diag::Table table, std::shared_ptr<QJsonObject> state, QString requestedKey) {
    // The frozen table and state outlive a report replacement in the nested event loop.
    QDialog dlg; dlg.setObjectName(QStringLiteral("diagnosticTable")); dlg.setWindowTitle(table.title); dlg.resize(960, 640);
    QObject::connect(owner, &QObject::destroyed, &dlg, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dlg);
    auto *search = new QLineEdit;
    search->setPlaceholderText(QCoreApplication::translate("diag", "Filter hierarchy…"));
    layout->addWidget(search);
    auto *tree = new QTreeView;
    auto *model = new HierarchyViewModel(table, tree);
    auto *proxy = new QSortFilterProxyModel(tree);
    proxy->setSourceModel(model); proxy->setRecursiveFilteringEnabled(true);
    proxy->setFilterKeyColumn(-1); proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    tree->setModel(proxy); tree->setUniformRowHeights(true); tree->setAlternatingRowColors(true);
    tree->setEditTriggers(QAbstractItemView::NoEditTriggers); tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    tree->header()->setStretchLastSection(true);
    layout->addWidget(tree, 1);
    auto *details = new QPlainTextEdit; details->setReadOnly(true);
    details->setMaximumHeight(dlg.fontMetrics().height() * 10);
    layout->addWidget(details);
    layout->addWidget(text(table.note, "muted"));
    const auto keyOf = [proxy](const QModelIndex &index) { return proxy->mapToSource(index.siblingAtColumn(0)).data(HierarchyViewModel::KeyRole).toString(); };
    QSet<QString> expanded;
    for (const auto &key : state->value(QStringLiteral("expanded")).toArray())
        if (model->byKey(key.toString()).isValid()) expanded.insert(key.toString());
    QString wanted = requestedKey.isEmpty() ? state->value(QStringLiteral("selected")).toString() : requestedKey;
    if (!model->byKey(wanted).isValid()) wanted.clear();
    bool updating = true;
    const auto restore = [&] {
        tree->collapseAll();
        for (const QString &key : expanded) {
            auto index = proxy->mapFromSource(model->byKey(key));
            for (auto p = index; p.isValid(); p = p.parent()) tree->expand(p);
        }
        const auto target = proxy->mapFromSource(model->byKey(wanted));
        if (target.isValid()) {
            for (auto p = target.parent(); p.isValid(); p = p.parent()) tree->expand(p);
            tree->setCurrentIndex(target); tree->scrollTo(target);
        } else { tree->selectionModel()->clear(); details->clear(); }
    };
    QObject::connect(tree, &QTreeView::expanded, &dlg, [&](const QModelIndex &index) {
        if (!updating && search->text().isEmpty()) { const auto key = keyOf(index); if (!key.isEmpty()) expanded.insert(key); }
    });
    QObject::connect(tree, &QTreeView::collapsed, &dlg, [&](const QModelIndex &index) {
        if (!updating && search->text().isEmpty()) expanded.remove(keyOf(index));
    });
    QObject::connect(tree->selectionModel(), &QItemSelectionModel::currentChanged, &dlg, [&](const QModelIndex &index) {
        QStringList lines;
        if (index.isValid()) {
            const auto source = proxy->mapToSource(index.siblingAtColumn(0));
            for (int c = 0; c < model->columnCount(); ++c)
                lines << table.headers.value(c) + QStringLiteral(": ") + source.siblingAtColumn(c).data().toString();
        }
        details->setPlainText(lines.join(QLatin1Char('\n')));
        if (!updating) wanted = keyOf(index);
    });
    if (!state->contains(QStringLiteral("expanded"))) {
        tree->expandToDepth(0);
        for (int i = 0; i < model->nodeCount(); ++i) {
            const auto index = proxy->mapFromSource(model->atNode(i));
            if (tree->isExpanded(index) && !keyOf(index).isEmpty()) expanded.insert(keyOf(index));
        }
    } else restore();
    if (!wanted.isEmpty()) restore();
    for (int c = 0; c < model->columnCount(); ++c) {
        tree->resizeColumnToContents(c);
        tree->setColumnWidth(c, std::min(tree->columnWidth(c), tree->fontMetrics().averageCharWidth() * 60));
    }
    updating = false;
    QObject::connect(search, &QLineEdit::textChanged, &dlg, [&](const QString &query) {
        updating = true;
        proxy->setFilterFixedString(query);
        if (query.isEmpty()) restore();
        else {
            tree->expandAll();
            const auto target = proxy->mapFromSource(model->byKey(wanted));
            if (target.isValid()) tree->setCurrentIndex(target);
            else { tree->selectionModel()->clear(); details->clear(); }
        }
        updating = false;
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    layout->addWidget(buttons);
    dlg.exec();
    QObject::disconnect(tree, nullptr, &dlg, nullptr);
    QObject::disconnect(tree->selectionModel(), nullptr, &dlg, nullptr);
    QObject::disconnect(search, nullptr, &dlg, nullptr);
    QJsonArray keys;
    // Preserve the unfiltered expansion state; never persist ambiguous/unknown IDs.
    for (const auto &key : expanded) keys.append(key);
    *state = QJsonObject{{"expanded", keys}, {"selected", wanted}};
}

// An explicit, read-only subscription to the already implemented ACPI generic
// netlink family. History is bounded to this viewing session; no firmware
// methods, helper commands or extra diagnostic scans are invoked.
void diagtools::inspectAcpiNotifications(QWidget *owner, const diag::Table &inventory, std::shared_ptr<QJsonObject> state) {
    auto tr=[](const char *s){return QCoreApplication::translate("diag",s);};
    QDialog dlg; dlg.setObjectName(QStringLiteral("liveAcpiNotifications")); dlg.setWindowTitle(tr("Live ACPI notifications"));dlg.resize(960,640);
    QObject::connect(owner,&QObject::destroyed,&dlg,&QDialog::reject);
    auto *layout=new QVBoxLayout(&dlg);
    layout->addWidget(text(tr("Events are received only while this viewer is open. Device links use exact identifiers in the captured inventory; they are not proof of historical binding or cause."),"muted"));
    auto *status=text(QString());layout->addWidget(status);
    auto *events=new QTreeWidget;events->setRootIsDecorated(false);events->setUniformRowHeights(true);
    events->setHeaderLabels({tr("Received (UTC)"),tr("Device class"),tr("Bus ID"),tr("Type (hex)"),tr("Data (hex)"),tr("Inventory match"),tr("Kernel sequence")});
    events->header()->setSectionResizeMode(QHeaderView::ResizeToContents);events->header()->setStretchLastSection(true);layout->addWidget(events,1);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close);layout->addWidget(buttons);
    auto *jump=buttons->addButton(tr("Inspect matched device…"),QDialogButtonBox::ActionRole);jump->setEnabled(false);
    auto *clear=buttons->addButton(tr("Clear visible notifications"),QDialogButtonBox::ActionRole);
    AcpiEvents receiver;
    quint64 gaps=0,evicted=0,received=0;
    auto updateStatus=[&]{status->setText(receiver.active()?tr("Received: %1 · older rows omitted: %2 · observed capture gaps: %3").arg(received).arg(evicted).arg(gaps):tr("ACPI netlink subscription unavailable (unsupported or inaccessible)."));};
    updateStatus();
    QHash<QString,QStringList> keys;
    for(qsizetype i=0;i<inventory.rows.size();++i){const auto id=inventory.rows.at(i).value(0);if(!id.isEmpty())keys[id]<<inventory.rowKeys.value(i);}
    QObject::connect(&receiver,&AcpiEvents::captureGap,&dlg,[&]{++gaps;updateStatus();});
    QObject::connect(&receiver,&AcpiEvents::notification,&dlg,[&](const QString &cls,const QString &id,uint type,uint data,uint sequence){
        ++received;
        const auto candidates=keys.value(id);
        const QString key=candidates.size()==1?candidates.first():QString();
        auto *row=new QTreeWidgetItem({QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs),cls,id,
            QStringLiteral("0x%1").arg(type,0,16),QStringLiteral("0x%1").arg(data,0,16),
            !key.isEmpty()?tr("Exact identifier candidate"):candidates.size()>1?tr("Ambiguous identifier"):tr("No verified inventory link"),QString::number(sequence)});
        row->setData(0,Qt::UserRole,key);events->addTopLevelItem(row);
        while(events->topLevelItemCount()>512){delete events->takeTopLevelItem(0);++evicted;}
        updateStatus();
    });
    QObject::connect(events,&QTreeWidget::itemSelectionChanged,&dlg,[&]{jump->setEnabled(events->currentItem()&&!events->currentItem()->data(0,Qt::UserRole).toString().isEmpty()&&events->currentItem()->isSelected());});
    QObject::connect(jump,&QPushButton::clicked,&dlg,[&]{if(auto *item=events->currentItem();item&&item->isSelected()){const auto key=item->data(0,Qt::UserRole).toString();if(!key.isEmpty())exploreHardware(&dlg,inventory,state,key);}});
    QObject::connect(clear,&QPushButton::clicked,&dlg,[&]{evicted+=quint64(events->topLevelItemCount());events->clear();updateStatus();});
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);dlg.exec();
    QObject::disconnect(&receiver,nullptr,&dlg,nullptr);
    QObject::disconnect(events,nullptr,&dlg,nullptr);
}

// The visual view consumes the frozen report only. Source capabilities cannot
// identify the negotiated contract or associate an unrelated supply with a port.
void diagtools::inspectPd(QWidget *parent,const diag::Table &ports,const diag::Table &profiles,const diag::Table &supplies) {
    auto tr=[](const char *s){return QCoreApplication::translate("diag",s);};
    QDialog dlg(parent); dlg.setObjectName(QStringLiteral("usbCPdProfile")); dlg.setWindowTitle(tr("USB-C PD Profile View")); dlg.resize(860,680);
    auto *layout=new QVBoxLayout(&dlg);
    layout->addWidget(text(tr("Captured partner capabilities only. Negotiated contract is unknown; the supply measurements below are not attributed to the selected port.")));
    auto *selector=new QComboBox; for(const auto &row:ports.rows) selector->addItem(row.value(0)); layout->addWidget(selector);
    auto *summary=text(QString()); layout->addWidget(summary);
    auto *chart=new BarChart; auto *chartScroll=new QScrollArea;
    chartScroll->setWidget(chart);chartScroll->setWidgetResizable(true); chartScroll->setMaximumHeight(210);layout->addWidget(chartScroll);
    auto *table=new QTreeWidget;table->setRootIsDecorated(false);table->setHeaderLabels(profiles.headers.mid(1));
    table->header()->setSectionResizeMode(QHeaderView::ResizeToContents); layout->addWidget(table,1);
    layout->addWidget(text(tr("Independent supply measurements and reported limits")));
    auto *supplyTable=new QTreeWidget; supplyTable->setRootIsDecorated(false);supplyTable->setHeaderLabels(supplies.headers);
    supplyTable->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    for(const auto &row:supplies.rows) new QTreeWidgetItem(supplyTable,row);
    layout->addWidget(supplyTable,1);
    auto update=[&]{
        table->clear(); QVector<BarChart::Bar> bars; const int selected=selector->currentIndex();
        if(selected<0 || selected>=ports.rows.size())return;
        const auto row=ports.rows.at(selected);
        QString note=tr("Port %1 · role %2 · partner %3 · reported maximum %4").arg(row.value(0),row.value(1),row.value(2),row.value(4));
        note+=QStringLiteral("\n")+tr("Power operation mode: %1").arg(row.value(5));
        int plotted=0;
        for(qsizetype i=0;i<profiles.rows.size();++i){
            const auto &profile=profiles.rows.at(i);if(profile.value(0)!=row.value(0))continue;
            new QTreeWidgetItem(table,profile.mid(1));
            bool ok=false;const double capacity=profile.value(5).toDouble(&ok);
            if(profiles.levels.value(i,Level::Unknown)!=Level::Info || !ok || !std::isfinite(capacity) || capacity<=0)continue;
            ++plotted;if(bars.size()<32) bars.append({profile.value(1),capacity,QStringLiteral("%1 W").arg(capacity,0,'g',8)});
        }
        if(bars.isEmpty())note+=QStringLiteral("\n")+tr("No verified positive source capacity in this capture.");
        else if(plotted>bars.size())note+=QStringLiteral("\n")+tr("First 32 verified profiles plotted; the table contains all captured profiles.");
        summary->setText(note);chart->setAccessibleName(note);chart->setBars(bars);chartScroll->setVisible(!bars.isEmpty());
    };
    QObject::connect(selector,&QComboBox::currentIndexChanged,&dlg,update);update();
    auto *close=new QDialogButtonBox(QDialogButtonBox::Close);layout->addWidget(close);QObject::connect(close,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);dlg.exec();
}
