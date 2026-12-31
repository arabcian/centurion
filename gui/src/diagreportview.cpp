#include "pageparts.h"
#include "glyphs.h"
#include "guisettings.h"
#include <QTextBlock>
#include <QMap>
#include <QItemSelectionModel>
#include "diagreportview.h"
#include "diagreporttools.h"
#include "edidinspector.h"
#include "diagnostichistoryview.h"
#include "diagnostichistorystore.h"
#include "workspacestate.h"
#include "diagsources.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include "sysadmin.h"
#include "theme.h"
#include "wraprow.h"
#include "toolcatalog.h"

#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QComboBox>
#include <QSplitter>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QMenu>

#include <algorithm>
#include <optional>

using diag::Level;
using namespace diagtools;

namespace {

QSettings guiSettings() {
    return QSettings(guisettings::file(), QSettings::IniFormat);
}

const char *color(Level l) {
    switch (l) {
    case Level::Attention: return theme::DANGER;
    case Level::Review: return theme::WARN;
    case Level::Ok: return theme::OK;
    case Level::Unknown: return theme::MUTED;
    case Level::Info: break;
    }
    return theme::FG_DIM;
}

QWidget *findingCard(const diag::Finding &f, DiagReportView *view) {
    auto *card = new QFrame;
    card->setObjectName(QStringLiteral("diagCard"));
    if (theme::experimentalEnabled()) card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    if (theme::experimentalEnabled()) card->setStyleSheet(QStringLiteral("QFrame#diagCard{border-left:3px solid %1}").arg(color(f.level)));
    else card->setStyleSheet(QStringLiteral("QFrame#diagCard{background:%1;border:1px solid %2;border-left:3px solid %3;border-radius:8px}"
                                       "QFrame#diagCard QLabel{background:transparent;border:none}")
                            .arg(theme::BG2, theme::BORDER, color(f.level)));
    card->setProperty("diagLevel", int(f.level));
    card->setProperty("diagSearch", f.title + QLatin1Char('\n') + f.detail + QLatin1Char('\n') + f.action + QLatin1Char('\n') + f.fixLabel);
    auto *col = new QVBoxLayout(card);
    col->setContentsMargins(12, 8, 12, 8);
    col->setSpacing(4);
    auto *head = new QHBoxLayout;
    auto *title = text(f.title);
    QFont bold = title->font();
    bold.setBold(true);
    title->setFont(bold);
    if (theme::experimentalEnabled()) head->addWidget(new glyphs::Tile(glyphs::level(int(f.level)), 22), 0, Qt::AlignTop);
    head->addWidget(title, 1);
    if (f.bootIds.isEmpty()) {
        auto *badge = new QLabel(diag::levelName(f.level));
        badge->setStyleSheet(QStringLiteral("color:%1;font-weight:600").arg(color(f.level)));
        head->addWidget(badge, 0, Qt::AlignTop);
    } else {
        // The level badge of a finding about boots is a link to exactly those boots.
        auto *badge = new QPushButton(diag::levelName(f.level) + QStringLiteral(" ›"));
        badge->setFlat(true);
        badge->setCursor(Qt::PointingHandCursor);
        badge->setStyleSheet(QStringLiteral("QPushButton{color:%1;font-weight:600;border:none;background:transparent;text-decoration:underline}").arg(color(f.level)));
        badge->setToolTip(QCoreApplication::translate("diag", "Show these %1 boot(s) in Boot History.").arg(f.bootIds.size()));
        QObject::connect(badge, &QPushButton::clicked, view, [view, ids = f.bootIds, why = f.title] { Q_EMIT view->showBoots(ids, why); });
        head->addWidget(badge, 0, Qt::AlignTop);
    }
    col->addLayout(head);
    if (!f.detail.isEmpty()) col->addWidget(text(f.detail, "dim"));
    if (!f.action.isEmpty()) col->addWidget(text(QStringLiteral("→ ") + f.action));
    // Technical terms in the finding: named on one quiet line, explained on hover.
    const QString terms = toolcatalog::explainTerms(f.title + QLatin1Char(' ') + f.detail + QLatin1Char(' ') + f.action);
    if (!terms.isEmpty()) {
        QStringList names;
        for (const QString &line : terms.split(QLatin1Char('\n'))) names << line.section(QStringLiteral(" — "), 0, 0);
        auto *glossary = text(QCoreApplication::translate("diag", "ⓘ Terms: %1").arg(names.join(QStringLiteral(" · "))), "muted");
        glossary->setToolTip(terms);
        col->addWidget(glossary);
    }
    if (!f.fix.isEmpty()) {
        auto *fix = new QPushButton(f.fixLabel);
        fix->setToolTip(QCoreApplication::translate("diag", "Makes this change now (asks for the administrator password)."));
        QObject::connect(fix, &QPushButton::clicked, view, [view, f] {
            sysadmin::act(view, f.fixLabel, QCoreApplication::translate("diag", "%1\n\n%2?").arg(f.title, f.fixLabel), f.fix,
                          [view](bool ok) { if (ok) Q_EMIT view->fixApplied(); });
        });
        col->addWidget(fix, 0, Qt::AlignLeft);
    }
    return card;
}

// A presentation key only; duplicate table/row keys are deliberately ambiguous.
QString tableKey(const diag::Table &t) {
    return QString::fromUtf8(QJsonDocument(QJsonArray{t.viewKind,t.title,QJsonArray::fromStringList(t.headers)}).toJson(QJsonDocument::Compact));
}
QString rowKey(const QTreeWidgetItem *item) {
    if (item->treeWidget() && item->treeWidget()->property("stableDeviceRows").toBool())
        return item->data(0, Qt::UserRole).toString();
    QJsonArray row;
    for (int c = 0; c < item->columnCount(); ++c) row.append(item->text(c));
    return QString::fromUtf8(QJsonDocument(row).toJson(QJsonDocument::Compact));
}
struct TableViewState {
    QJsonObject header;
    QSet<QString> selected;
    QString current;
    bool hasCurrent = false;
    int scroll = 0;
};
TableViewState captureTable(QTreeWidget *tree) {
    TableViewState state;
    state.header = workspace::captureHeader(tree);
    state.scroll = tree->verticalScrollBar()->value();
    QMap<QString,int> counts;
    for (int i=0;i<tree->topLevelItemCount();++i) ++counts[rowKey(tree->topLevelItem(i))];
    for (const auto *item : tree->selectedItems()) {
        const auto key = rowKey(item); if (!key.isEmpty() && counts.value(key)==1 && !item->isHidden()) state.selected.insert(key);
    }
    if (const auto *item = tree->currentItem(); item && !item->isHidden()) {
        state.current = rowKey(item); state.hasCurrent = !state.current.isEmpty() && counts.value(state.current)==1;
    }
    return state;
}
void restoreTable(QTreeWidget *tree,const TableViewState &state) {
    workspace::restoreHeader(tree,state.header,true);
    QMap<QString,int> counts;
    for (int i=0;i<tree->topLevelItemCount();++i) ++counts[rowKey(tree->topLevelItem(i))];
    for (int i=0;i<tree->topLevelItemCount();++i) {
        auto *item = tree->topLevelItem(i); const auto key = rowKey(item);
        if (key.isEmpty() || counts.value(key)!=1 || item->isHidden()) continue;
        if (state.hasCurrent && state.current==key) tree->setCurrentItem(item,0,QItemSelectionModel::NoUpdate);
        item->setSelected(state.selected.contains(key));
    }
    tree->verticalScrollBar()->setValue(state.scroll);
}

/// `most`: rows shown before the table scrolls on its own.
QWidget *tableWidget(const diag::Table &t, const std::shared_ptr<QJsonObject> &hardwareState, int most = 14) {
    const bool studio = theme::experimentalEnabled();
    QWidget *box = nullptr;
    QVBoxLayout *col = nullptr;
    if (studio) {  // a card like the others, with its name in the middle
        auto *card = new QGroupBox(QString(t.title).replace(QLatin1Char('&'), QStringLiteral("&&")));
        glyphs::title(card, "table");
        box = card;
        col = new QVBoxLayout(card);
        col->setSpacing(theme::GAP_S);
        // As tall as its rows: the free height belongs under the last card, not between title and table.
        card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    } else {
        box = new QWidget;
        col = new QVBoxLayout(box);
        col->setContentsMargins(0, 4, 0, 0);
        col->setSpacing(3);
        auto *title = text(t.title);
        title->setWordWrap(false);  // a wrapping label in a scroll area reserves height it does not use
        QFont bold = title->font();
        bold.setBold(true);
        title->setFont(bold);
        col->addWidget(title);
    }
    if (t.rows.isEmpty()) {
        {
        auto *none = text(QCoreApplication::translate("diag", "(nothing to list)"), "muted");
        if (studio) none->setAlignment(Qt::AlignCenter);
        col->addWidget(none);
    }
    } else {
        auto *tree = new QTreeWidget;
        int columns = qMax(1, int(t.headers.size()));
        for (const QStringList &row : t.rows) columns = qMax(columns, int(row.size()));
        tree->setColumnCount(columns);
        tree->setProperty("workspaceTableKey",tableKey(t));
        tree->setProperty("stableDeviceRows", (t.viewKind == QStringLiteral("hardware-device-tree") || t.viewKind == QStringLiteral("acpi-wmi-tree")));
        tree->setHeaderLabels(t.headers);
        tree->setHeaderHidden(t.headers.isEmpty());
        tree->setRootIsDecorated(false);
        tree->setAlternatingRowColors(true);
        tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
        tree->setUniformRowHeights(true);
        tree->setWordWrap(false);
        tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
        tree->setSortingEnabled(false);
        for (int i = 0; i < t.rows.size(); ++i) {
            auto *it = new QTreeWidgetItem(t.rows[i]);
            if ((t.viewKind == QStringLiteral("hardware-device-tree") || t.viewKind == QStringLiteral("acpi-wmi-tree"))) it->setData(0, Qt::UserRole, t.rowKeys.value(i));
            for (int c = 0; c < t.rows[i].size(); ++c) it->setToolTip(c, t.rows[i][c]);
            const Level l = i < t.levels.size() ? t.levels[i] : Level::Info;
            if (l == Level::Attention || l == Level::Review || l == Level::Ok) glyphs::cell(it, 0, glyphs::level(int(l)));
            if (l == Level::Attention || l == Level::Review || l == Level::Ok) it->setForeground(0, QColor(color(l)));
            tree->addTopLevelItem(it);
        }
        for (int c = 0; c < tree->columnCount(); ++c) {
            tree->resizeColumnToContents(c);
            tree->setColumnWidth(c, qMin(tree->columnWidth(c), tree->fontMetrics().horizontalAdvance(QString(80, QLatin1Char('M')))));
        }
        tree->header()->setStretchLastSection(true);
        // Preserve diagnostic order until a user explicitly requests sorting.
        tree->header()->setSectionsClickable(true);
        QObject::connect(tree->header(), &QHeaderView::sectionClicked, tree, [tree](int column) {
            if (!tree->isSortingEnabled()) {
                tree->setSortingEnabled(true);
                tree->sortByColumn(column, Qt::AscendingOrder);
            }
        });
        // Sized to its rows (up to `most`) so the page scrolls as one, not a stack of small scroll boxes.
        const int rowH = tree->sizeHintForRow(0) > 0 ? tree->sizeHintForRow(0) : tree->fontMetrics().height() + 6;
        const int shown = qMin(int(t.rows.size()), most);
        tree->setProperty("mostRows", most);
        // Room for a horizontal scroll bar: wide tables (many columns, long values) get one, and it must not cover the last row.
        tree->setFixedHeight(rowH * shown + (t.headers.isEmpty() ? 0 : tree->header()->sizeHint().height()) + 2 * tree->frameWidth() + 4 +
                             tree->horizontalScrollBar()->sizeHint().height());
        col->addWidget(tree);
    }
    if (!t.rows.isEmpty() && t.parents.size() == t.rows.size()) {
        auto *explore = new QPushButton(QCoreApplication::translate("diag", "Explore hierarchy…"));
        glyphs::button(explore, "link");
        col->addWidget(explore, 0, studio ? Qt::AlignHCenter : Qt::AlignLeft);
        if ((t.viewKind == QStringLiteral("hardware-device-tree") || t.viewKind == QStringLiteral("acpi-wmi-tree"))) {
            QObject::connect(explore, &QPushButton::clicked, explore, [explore, box, t, hardwareState] {
                QString key;
                if (auto *flat = box->findChild<QTreeWidget *>(); flat && flat->currentItem() && flat->currentItem()->isSelected())
                    key = flat->currentItem()->data(0, Qt::UserRole).toString();
                exploreHardware(explore, t, hardwareState, key);
            });
        } else QObject::connect(explore, &QPushButton::clicked, explore, [explore, t] {
            QDialog dlg(explore->window()); dlg.setObjectName(QStringLiteral("diagnosticExploreTable")); dlg.setWindowTitle(t.title); dlg.resize(900, 600);
            auto *layout = new QVBoxLayout(&dlg);
            auto *search = new QLineEdit; search->setPlaceholderText(QCoreApplication::translate("diag", "Filter hierarchy…"));
            layout->addWidget(search);
            auto *tree = new QTreeWidget; tree->setColumnCount(qMax(1, int(t.headers.size())));
            tree->setHeaderLabels(t.headers); tree->setUniformRowHeights(true);
            tree->setAlternatingRowColors(true); tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
            QList<QTreeWidgetItem *> items;
            for (int i = 0; i < t.rows.size(); ++i) {
                auto *item = new QTreeWidgetItem(t.rows.at(i));
                const int parent = t.parents.at(i);
                if (parent >= 0 && parent < i) items.at(parent)->addChild(item);
                else tree->addTopLevelItem(item);
                for (int c = 0; c < t.rows.at(i).size(); ++c) item->setToolTip(c, t.rows.at(i).at(c));
                items << item;
            }
            tree->expandToDepth(1);
            tree->header()->setStretchLastSection(true);
            // Whole numbers and dates; a very long text stops where its column would push the others out.
            for (int c = 0; c < tree->columnCount(); ++c) {
                tree->resizeColumnToContents(c);
                tree->setColumnWidth(c, std::min(tree->columnWidth(c), tree->fontMetrics().averageCharWidth() * 60));
            }
            layout->addWidget(tree, 1);
            auto *details = new QPlainTextEdit; details->setReadOnly(true); details->setMaximumHeight(dlg.fontMetrics().height() * 8);
            layout->addWidget(details);
            QObject::connect(tree, &QTreeWidget::currentItemChanged, &dlg, [details, t](QTreeWidgetItem *item) {
                QStringList lines;
                if (item) for (int c = 0; c < t.headers.size(); ++c) lines << t.headers.at(c) + QStringLiteral(": ") + item->text(c);
                details->setPlainText(lines.join(QLatin1Char('\n')));
            });
            QObject::connect(search, &QLineEdit::textChanged, &dlg, [tree, items](const QString &query) {
                // Reverse insertion order: a matching descendant keeps its ancestors visible.
                for (auto it = items.crbegin(); it != items.crend(); ++it) {
                    auto *item = *it; bool match = query.isEmpty();
                    for (int c = 0; c < tree->columnCount() && !match; ++c) match = item->text(c).contains(query, Qt::CaseInsensitive);
                    for (int c = 0; c < item->childCount() && !match; ++c) match = !item->child(c)->isHidden();
                    item->setHidden(!match);
                    if (match && !query.isEmpty()) item->setExpanded(true);
                }
            });
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
            QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            layout->addWidget(buttons); dlg.exec();
        });
    }
    if (!t.note.isEmpty()) {
        auto *note = text(t.note, "muted");
        if (studio && !t.note.contains(QLatin1Char('\n'))) note->setAlignment(Qt::AlignCenter);
        col->addWidget(note);
    }
    return box;
}

}  // namespace

DiagReportView::DiagReportView(QWidget *parent) : QWidget(parent) {
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(4);
    auto *top = new QHBoxLayout;
    verdict_ = new QLabel;
    verdict_->setStyleSheet(QStringLiteral("font-weight:700"));
    headline_ = theme::experimentalEnabled() ? new pageparts::Note(1000) : new QLabel;
    headline_->setWordWrap(true);
    headline_->setTextFormat(Qt::PlainText);
    top->addWidget(verdict_);
    top->addWidget(headline_, 1);
    copy_ = new QPushButton(tr("Copy report"));
    glyphs::button(copy_, "copy");
    save_ = new QPushButton(tr("Save report…"));
    glyphs::button(save_, "save");
    copy_->setEnabled(false);
    save_->setEnabled(false);
    v->addLayout(top);
    auto *actions = actions_ = pageparts::wrapRow();
    snapshot_ = text(QString(), "muted");
    actions->addWidget(snapshot_, 1);
    preview_ = new QPushButton(tr("Export preview…"));
    glyphs::button(preview_, "export");
    actions->addWidget(preview_);
    pin_ = new QPushButton(tr("Pin Snapshot")); glyphs::button(pin_, "star"); compare_ = new QPushButton(tr("Compare Snapshot…"));
    glyphs::button(compare_, "compare");
    pin_->setEnabled(false); compare_->setEnabled(false);
    actions->addWidget(pin_); actions->addWidget(compare_);
    archive_ = new QPushButton(tr("History…")); glyphs::button(archive_, "history"); archive_->setEnabled(false);
    actions->addWidget(archive_); connect(archive_, &QPushButton::clicked, this, &DiagReportView::archiveWorkspace);
    auto *crossBoot = crossBoot_ = new QPushButton(tr("Cross-Boot History…"));
    glyphs::button(crossBoot, "history");
    actions->addWidget(crossBoot); connect(crossBoot,&QPushButton::clicked,this,[this]{diagnostichistory::open(this);});
    evidence_ = new QPushButton(tr("Evidence…")); glyphs::button(evidence_, "lens"); evidence_->setEnabled(false);
    actions->addWidget(evidence_); connect(evidence_, &QPushButton::clicked, this, &DiagReportView::evidenceWorkspace);
    connect(pin_, &QPushButton::clicked, this, [this] {
        if (!hasReport_) return;
        baselineCode_ = report_.code; baselineText_ = report_.toText(); baselineTime_ = snapshot_->text();
        compare_->setEnabled(true);
    });
    connect(compare_, &QPushButton::clicked, this, [this] {
        if (!hasReport_ || baselineCode_ != report_.code || baselineText_.isEmpty()) return;
        QDialog dlg(this); dlg.setObjectName(QStringLiteral("diagnosticSnapshotComparison")); dlg.setWindowTitle(tr("Diagnostic Snapshot Comparison")); dlg.resize(1000, 650);
        auto *layout = new QVBoxLayout(&dlg);
        const auto current = report_.toText();
        layout->addWidget(text(current == baselineText_ ? tr("Reports are textually identical.") : tr("Reports differ. Differences are not proof of a hardware change.")));
        auto *split = new QSplitter(Qt::Horizontal);
        for (const auto &entry : {qMakePair(baselineTime_,baselineText_),qMakePair(snapshot_->text(),current)}) {
            auto *panel = new QWidget; auto *v = new QVBoxLayout(panel); v->addWidget(text(entry.first));
            auto *raw = new QPlainTextEdit(entry.second); raw->setReadOnly(true); raw->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont)); v->addWidget(raw); split->addWidget(panel);
        }
        layout->addWidget(split,1); auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close); connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject); layout->addWidget(buttons); dlg.exec();
    });
    actions->addWidget(copy_);
    actions->addWidget(save_);
    v->addLayout(actions);
    connect(preview_, &QPushButton::clicked, this, &DiagReportView::previewExport);
    about_ = text(QString(), "muted");
    v->addWidget(about_);
    auto *filters = new QHBoxLayout;
    search_ = new QLineEdit;
    search_->setPlaceholderText(tr("Search findings and readings…"));
    search_->setClearButtonEnabled(true);
    search_->setToolTip(tr("Filters findings and table rows only. The verdict, limits and full export are unchanged."));
    filters->addWidget(search_, 1);
    severity_ = new QComboBox;
    severity_->addItem(tr("All finding levels"), -1);
    for (Level l : {Level::Attention, Level::Review, Level::Unknown, Level::Info, Level::Ok})
        severity_->addItem(diag::levelName(l), int(l));
    filters->addWidget(severity_);
    sections_ = new QComboBox;
    sections_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    sections_->setMinimumContentsLength(12);
    filters->addWidget(sections_, 1);
    v->addLayout(filters);
    filterInfo_ = text(QString(), "muted");
    v->addWidget(filterInfo_);
    scroll_ = new QScrollArea;
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    body_ = new QWidget;
    bodyLayout_ = new QVBoxLayout(body_);
    bodyLayout_->setContentsMargins(0, 2, 6, 6);
    bodyLayout_->setSpacing(8);
    scroll_->setWidget(body_);
    v->addWidget(scroll_, 1);
    reportTabs_ = new QTabWidget;
    reportTabs_->setUsesScrollButtons(true);
    reportTabs_->setElideMode(Qt::ElideNone);
    v->addWidget(reportTabs_, 1);
    if (theme::experimentalEnabled()) {
        using namespace pageparts;
        search_->setFixedWidth(420);
        search_->setProperty("pill", true);
        severity_->setMinimumWidth(190);
        sections_->setMinimumWidth(190);
        centred({about_, filterInfo_, snapshot_, headline_});
        top->setStretchFactor(headline_, 0);
        top->insertStretch(0, 1);
        top->addStretch(1);
        head_ = (new ActionBar(severity_, search_, sections_))->bare(HEAD_ROW);
        v->insertWidget(1, head_);
        for (QLabel *remark : {filterInfo_, snapshot_, about_}) v->addWidget(remark);
        // Two on each side of four: the same on both halves, also where the bar takes two lines.
        bar_ = new ActionBar(strip({archive_, crossBoot_}), new FoldRow({evidence_, copy_, preview_, save_}, theme::GAP_S), strip({pin_, compare_}));
        v->addWidget(bar_);
    }
    connect(search_, &QLineEdit::textChanged, this, &DiagReportView::filterReport);
    connect(severity_, &QComboBox::currentIndexChanged, this, &DiagReportView::filterReport);
    connect(sections_, &QComboBox::activated, this, [this](int i) {
        if (i > 0 && i <= sectionWidgets_.size()) {
            QWidget *target = sectionWidgets_.at(i - 1);
            if (findingWidgets_.contains(target) && target->isHidden()) {
                for (QWidget *w : findingWidgets_) if (!w->isHidden()) { target = w; break; }
            }
            if (target->isHidden()) return;
            auto *area = scroll_;
            for (int tab = 0; tab < reportTabs_->count(); ++tab) {
                auto *page = static_cast<QScrollArea *>(reportTabs_->widget(tab));
                if (!page->isAncestorOf(target)) continue;
                reportTabs_->setCurrentIndex(tab);
                area = page;
                break;
            }
            area->ensureWidgetVisible(target, 0, 8);
        }
    });

    // All external exports use the same frozen review path; binary and raw data
    // require explicit selection instead of bypassing review via the main buttons.
    connect(copy_, &QPushButton::clicked, this, &DiagReportView::previewExport);
    connect(save_, &QPushButton::clicked, this, &DiagReportView::previewExport);
    setMessage(QString());
}

void DiagReportView::setRunControls(QPushButton *run, const QList<QPushButton *> &more, const QList<QLabel *> &remarks) {
    using namespace pageparts;
    auto *page = static_cast<QVBoxLayout *>(layout());
    auto *old = bar_;
    bar_ = new ActionBar(strip({archive_, crossBoot_, evidence_}), new Keys(copy_, primary(run), save_), strip({preview_, pin_, compare_}));
    old->hide();
    old->deleteLater();
    if (!more.isEmpty()) {
        auto *row = strip({});
        for (QPushButton *key : more) row->layout()->addWidget(key);
        page->insertWidget(page->indexOf(head_), (new ActionBar(nullptr, row, nullptr))->bare(HEAD_ROW));
    }
    for (QLabel *remark : remarks) { remark->setAlignment(Qt::AlignCenter); page->addWidget(remark); }
    page->addWidget(bar_);
}

void DiagReportView::clearBody() {
    findingWidgets_.clear();
    sectionWidgets_.clear();
    tables_.clear();
    sections_->clear();
    while (reportTabs_->count()) {
        QWidget *page = reportTabs_->widget(0);
        reportTabs_->removeTab(0);
        delete page;
    }
    reportTabs_->hide();
    scroll_->show();
    while (QLayoutItem *item = bodyLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
}

void DiagReportView::setMessage(const QString &s) {
    hasReport_ = false;
    report_ = {};
    clearBody();
    search_->clear();
    severity_->setCurrentIndex(0);
    for (QWidget *w : {static_cast<QWidget *>(search_), static_cast<QWidget *>(severity_), static_cast<QWidget *>(sections_)}) w->setEnabled(false);
    if (head_ && compact_) head_->hide();
    snapshot_->clear();
    filterInfo_->clear();
    preview_->setEnabled(false); pin_->setEnabled(false); compare_->setEnabled(false); archive_->setEnabled(false); evidence_->setEnabled(false);
    verdict_->clear();
    verdict_->setVisible(false);
    headline_->setText(s);
    about_->setVisible(false);
    copy_->setEnabled(false);
    save_->setEnabled(false);
    bodyLayout_->addStretch();
    if (theme::experimentalEnabled()) {
        // The picture stands over the sentence; without one there is nothing to picture.
        if (!s.isEmpty()) bodyLayout_->addWidget(new glyphs::Tile(QStringLiteral("checklist"), 56), 0, Qt::AlignCenter);
        bodyLayout_->addStretch();
    }
}

void DiagReportView::setReport(const diag::Report &r) {
    // Preserve position and filters only for a replacement of the same visible report.
    const bool same = hasReport_ && report_.code == r.code;
    auto *activeScroll = reportTabs_->count() ? static_cast<QScrollArea *>(reportTabs_->currentWidget()) : scroll_;
    const auto oldTab = activeScroll->property("reportTab");
    const int oldScroll = same ? activeScroll->verticalScrollBar()->value() : 0;
    QMap<QString,TableViewState> previousTables;
    QMap<QString,int> oldCounts;
    if (same) {
        for (auto *tree : tables_) ++oldCounts[tree->property("workspaceTableKey").toString()];
        for (auto *tree : tables_) {
            const auto key = tree->property("workspaceTableKey").toString();
            if (oldCounts.value(key)==1) previousTables.insert(key,captureTable(tree));
        }
    }
    const diag::Report replacement = r;  // caller may pass report() itself
    clearBody();
    report_ = replacement;
    diag::Report current = report_;
    if (part_) {
        current.tables.removeIf([this](const diag::Table &t) { return t.tab != *part_; });
        if (*part_ != diag::ReportTab::Overview) { current.findings.clear(); current.limits.clear(); current.raw.clear(); }
    }
    hasReport_ = true;
    using diag::ReportTab;
    QMap<ReportTab, QVBoxLayout *> tabLayouts;
    int restoredTab = 0;
    const bool hasRaw = !current.raw.trimmed().isEmpty();
    const bool nvidia = current.code == QLatin1String("S06");
    const bool firmware = current.code == QLatin1String("S11");
    if (nvidia || firmware || current.code == QLatin1String("S01") || current.code == QLatin1String("S03") ||
        current.code == QLatin1String("S04") || current.code == QLatin1String("S10")) {
        const QList<QPair<ReportTab, QString>> tabs = nvidia ? QList<QPair<ReportTab, QString>>{
            {ReportTab::Overview, tr("Parameters")},
            {ReportTab::ModuleMetadata, tr("Discovered Module Parameters")},
        } : QList<QPair<ReportTab, QString>>{
            {ReportTab::Overview, current.code == QLatin1String("S10") ? tr("RAM & Swap") : tr("Overview")},
            {ReportTab::Modes, tr("Modes & Timing")},
            {ReportTab::Edid, tr("EDID Inspector")},
            {ReportTab::DeviceTree, firmware ? tr("Devices & WMI") : tr("Hardware Device Tree")},
            {ReportTab::KernelEvents, tr("Kernel Events")},
            {ReportTab::FirmwareSettings, tr("Firmware Settings")},
            {ReportTab::AcpiTables, tr("ACPI Tables")},
            {ReportTab::Numa, tr("NUMA")},
            {ReportTab::CpuCache, tr("CPU & Cache")},
            {ReportTab::MemoryDevices, tr("Memory Devices")},
            {ReportTab::ModuleChanges, tr("Module Changes")},
            {ReportTab::Technical, tr("Technical Details")},
        };
        // Experimental: the report's own text stands under the modes and timings, not on a page of its own.
        const bool rawWithModes = theme::experimentalEnabled() && std::any_of(current.tables.cbegin(), current.tables.cend(),
                                      [](const diag::Table &table) { return table.tab == ReportTab::Modes; });
        for (const auto &[tab, label] : tabs) {
            if (rawWithModes && tab == ReportTab::Technical) continue;
            const bool hasTables = std::any_of(current.tables.cbegin(), current.tables.cend(),
                                               [tab](const diag::Table &table) { return table.tab == tab; });
            if (tab != ReportTab::Overview && !hasTables && !(tab == ReportTab::Technical && hasRaw)) continue;
            auto *page = new QScrollArea;
            page->setWidgetResizable(true);
            page->setFrameShape(QFrame::NoFrame);
            page->setProperty("reportTab", int(tab));
            auto *content = new QWidget;
            auto *layout = new QVBoxLayout(content);
            layout->setContentsMargins(0, 2, 6, 6);
            layout->setSpacing(8);
            page->setWidget(content);
            tabLayouts.insert(tab, layout);
            const int index = reportTabs_->addTab(page, QString(label).replace(QLatin1Char('&'), QStringLiteral("&&")));
            if (same && oldTab.isValid() && oldTab.toInt() == int(tab)) restoredTab = index;
        }
        scroll_->hide();
        reportTabs_->show();
    }
    auto *overview = tabLayouts.value(ReportTab::Overview, bodyLayout_);
    if (!same) {
        const QSignalBlocker b1(search_), b2(severity_);
        search_->clear();
        severity_->setCurrentIndex(0);
    }
    if (head_) head_->show();
    search_->setEnabled(true);
    severity_->setEnabled(true);
    sections_->setEnabled(true);
    preview_->setEnabled(true); pin_->setEnabled(true); compare_->setEnabled(baselineCode_ == report_.code && !baselineText_.isEmpty());
    capturedAt_ = QDateTime::currentDateTimeUtc().toString(Qt::ISODate); captureBoot_ = diagsrc::bootId();
    archive_->setEnabled(!current.code.isEmpty()); evidence_->setEnabled(true);
    snapshot_->setText(tr("Report displayed: %1 · snapshot, not live data").arg(QDateTime::currentDateTime().toString(Qt::ISODate)));
    sections_->addItem(tr("Jump to section…"));
    auto addSection = [this](const QString &name, QWidget *w) {
        sections_->addItem(name);
        sectionWidgets_ << w;
    };
    const Level v = report_.verdict();
    verdict_->setText(diag::levelName(v));
    verdict_->setStyleSheet(QStringLiteral("font-weight:700;color:%1").arg(color(v)));
    verdict_->setVisible(true);
    headline_->setText(QStringLiteral("· ") + report_.headline());
    about_->setText(current.about);
    about_->setVisible(!current.about.isEmpty() && !compact_);
    if (compact_) headline_->setToolTip(current.about);
    copy_->setEnabled(true);
    save_->setEnabled(true);

    // Most serious first, the order within a level as the diagnostic wrote it.
    QList<diag::Finding> findings = current.findings;
    std::stable_sort(findings.begin(), findings.end(), [](const diag::Finding &a, const diag::Finding &b) { return a.level > b.level; });
    for (const diag::Finding &f : findings) {
        auto *card = findingCard(f, this);
        if (findingWidgets_.isEmpty()) addSection(tr("Findings"), card);
        findingWidgets_ << card;
        overview->addWidget(card);
    }
    diag::Table edidBytes;
    for (const auto &table : current.tables) {
        if (table.viewKind == QStringLiteral("edid-bytes")) edidBytes = table;
    }
    for (const diag::Table &t : current.tables) {
        auto *w = tableWidget(t, t.viewKind == QStringLiteral("acpi-wmi-tree") ? acpiTreeState_ : hardwareTreeState_,
                              theme::experimentalEnabled() && current.tables.size() == 1 ? 40 : 14);  // alone, it has the page
        auto *tree = w->findChild<QTreeWidget *>();
        if (tree) tables_ << tree;
        if (tree && t.parameterNameColumn >= 0) {
            auto *copyName = new QPushButton(tr("Copy parameter names"));
            copyName->setToolTip(tr("Copy the selected parameter names for modprobe.d (Ctrl+C)."));
            w->layout()->addWidget(copyName);
            const auto copySelected = [tree, column = t.parameterNameColumn] {
                QStringList names;
                for (auto *item : tree->selectedItems())
                    if (!item->isHidden()) names << item->text(column).section(QLatin1Char('/'), -1);
                if (!names.isEmpty()) QApplication::clipboard()->setText(names.join(QLatin1Char('\n')));
            };
            const auto updateCopy = [tree, copyName] {
                const auto items = tree->selectedItems();
                copyName->setEnabled(std::any_of(items.cbegin(), items.cend(), [](auto *item) { return !item->isHidden(); }));
            };
            connect(tree, &QTreeWidget::itemSelectionChanged, copyName, updateCopy);
            connect(copyName, &QPushButton::clicked, tree, copySelected);
            auto *shortcut = new QShortcut(QKeySequence::Copy, tree);
            shortcut->setContext(Qt::WidgetWithChildrenShortcut);
            connect(shortcut, &QShortcut::activated, tree, copySelected);
            updateCopy();
        }
        const bool rawEdid = t.viewKind == QStringLiteral("edid-bytes");
        if (tree && !edidBytes.rows.isEmpty() && (rawEdid || t.viewKind == QStringLiteral("edid-fields")
                                                  || t.viewKind == QStringLiteral("edid-timings"))) {
            auto *inspect = new QPushButton(rawEdid ? tr("Inspect captured EDID bytes…") : tr("Inspect selected byte offset…"));
            w->layout()->addWidget(inspect);
            const auto openEdid = [w, bytes = edidBytes, rawEdid](QTreeWidgetItem *item) {
                if (!item) {
                    if (rawEdid) inspectEdid(w, bytes, {}, 0);
                    return;
                }
                bool valid = false;
                const int offset = item->text(rawEdid ? 2 : 1).toInt(&valid, 16);
                if (valid) inspectEdid(w, bytes, item->text(0), offset);
            };
            connect(inspect, &QPushButton::clicked, w, [tree, openEdid] { openEdid(tree->currentItem()); });
            connect(tree, &QTreeWidget::itemDoubleClicked, w, [openEdid](QTreeWidgetItem *item, int) { openEdid(item); });
            if (!rawEdid) {
                const auto update = [tree, inspect] { inspect->setEnabled(tree->currentItem() != nullptr); };
                connect(tree, &QTreeWidget::currentItemChanged, w, update);
                update();
            }
        }
        if(t.viewKind==QStringLiteral("acpi-wmi-tree")) {
            auto *listen=new QPushButton(tr("Live ACPI notifications…"));w->layout()->addWidget(listen);
            connect(listen,&QPushButton::clicked,w,[w,t,state=acpiTreeState_]{inspectAcpiNotifications(w,t,state);});
        }
        if(t.viewKind==QStringLiteral("pd-ports")) {
            diag::Table profiles,supplies;
            for(const auto &candidate:current.tables){if(candidate.viewKind==QStringLiteral("pd-profiles"))profiles=candidate;else if(candidate.viewKind==QStringLiteral("pd-supplies"))supplies=candidate;}
            auto *inspect=new QPushButton(tr("Visualize captured PD profiles…"));w->layout()->addWidget(inspect);
            connect(inspect,&QPushButton::clicked,w,[w,t,profiles,supplies]{inspectPd(w,t,profiles,supplies);});
        }
        addSection(t.title, w);
        tabLayouts.value(t.tab, overview)->addWidget(w);
    }
    if (!current.limits.isEmpty()) {
        auto *lim = text(tr("Limits of this check:") + QStringLiteral("\n• ") + current.limits.join(QStringLiteral("\n• ")), "muted");
        addSection(tr("Limits of this check:"), lim);
        overview->addWidget(lim);
    }
    bool rawUnderModes = false;  // then it takes the spare height of that page
    if (hasRaw) {
        auto *raw = new QPlainTextEdit(current.raw.trimmed());
        raw->setReadOnly(true);
        raw->setLineWrapMode(QPlainTextEdit::NoWrap);
        raw->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        raw->setMinimumHeight(220);
        if (auto *technical = tabLayouts.value(ReportTab::Technical)) {
            addSection(tr("Technical details"), raw);
            technical->addWidget(raw, 1);
        } else if (auto *modes = theme::experimentalEnabled() ? tabLayouts.value(ReportTab::Modes) : nullptr) {
            auto *card = new QGroupBox(tr("Technical Details"));
            glyphs::title(card, "table");
            (new QVBoxLayout(card))->addWidget(raw);
            addSection(tr("Technical details"), card);
            modes->addWidget(card, 1);
            rawUnderModes = true;
        } else {
            auto *toggle = new QPushButton(tr("Show technical details"));
            glyphs::button(toggle, "table");
            toggle->setCheckable(true);
            raw->setVisible(false);
            connect(toggle, &QPushButton::toggled, this, [toggle, raw](bool on) {
                raw->setVisible(on);
                toggle->setText(on ? tr("Hide technical details") : tr("Show technical details"));
            });
            connect(toggle, &QPushButton::clicked, this, [](bool on) { guiSettings().setValue(QStringLiteral("diag/technical"), on); });
            toggle->setChecked(guiSettings().value(QStringLiteral("diag/technical"), false).toBool());
            addSection(tr("Technical details"), toggle);
            auto *rawLayout = tabLayouts.value(ReportTab::ModuleMetadata, overview);
            rawLayout->addWidget(toggle, 0, theme::experimentalEnabled() ? Qt::AlignHCenter : Qt::AlignLeft);
            rawLayout->addWidget(raw);
        }
    }
    if (part_ && *part_ != diag::ReportTab::Overview && current.tables.isEmpty()) overview->addWidget(text(tr("The report has no readings of this kind."), "muted"));
    if (tabLayouts.isEmpty()) overview->addStretch(theme::experimentalEnabled() ? 1 : 0);
    for (auto it = tabLayouts.cbegin(); it != tabLayouts.cend(); ++it)
        if (it.key() != ReportTab::Technical && !(rawUnderModes && it.key() == ReportTab::Modes)) it.value()->addStretch(theme::experimentalEnabled() ? 1 : 0);
    filterReport();
    if (reportTabs_->count()) reportTabs_->setCurrentIndex(restoredTab);
    auto *area = reportTabs_->count() ? static_cast<QScrollArea *>(reportTabs_->currentWidget()) : scroll_;
    area->widget()->layout()->activate();
    QMap<QString,int> newCounts;
    for (auto *tree : tables_) ++newCounts[tree->property("workspaceTableKey").toString()];
    for (auto *tree : tables_) {
        const auto key = tree->property("workspaceTableKey").toString();
        if (newCounts.value(key)==1 && previousTables.contains(key)) restoreTable(tree,previousTables.value(key));
    }
    if (area->property("reportTab") == oldTab) area->verticalScrollBar()->setValue(oldScroll);
}

void DiagReportView::setFilterText(const QString &text) {
    if (search_->text() != text) search_->setText(text);  // textChanged → filterReport
    else filterReport();
}

void DiagReportView::setPart(diag::ReportTab part) {
    part_ = part;
    severity_->setVisible(part == diag::ReportTab::Overview);
}

void DiagReportView::setCompact(bool compact) {
    compact_ = compact;
    if (compact && !more_) {
        // One menu for the tools that are used now and then; each entry follows its (hidden) button's state.
        auto *more = new QPushButton(tr("More…"));
        glyphs::button(more, "sliders");
        more->setToolTip(tr("Export preview, snapshots, history and evidence relationships of this report."));
        auto *menu = new QMenu(more);
        for (QPushButton *b : {preview_, pin_, compare_, archive_, crossBoot_, evidence_}) {
            QAction *a = menu->addAction(b->text());
            connect(a, &QAction::triggered, b, &QPushButton::click);
            connect(menu, &QMenu::aboutToShow, a, [a, b] { a->setEnabled(b->isEnabled()); });
        }
        more->setMenu(menu);
        if (theme::experimentalEnabled()) {
            // The page around it has the bar: here one row over the report, away while there is none.
            auto *old = head_;
            head_ = (new pageparts::ActionBar(pageparts::strip({severity_, sections_}), nullptr, pageparts::strip({more, copy_, save_})))->bare(pageparts::HEAD_ROW);
            static_cast<QVBoxLayout *>(layout())->insertWidget(1, head_);
            search_->setParent(this);  // still the incident focus, set by the page
            search_->hide();
            delete old;  // at once: it would still put the two lists it held in their old places
            bar_->hide();
            head_->setVisible(hasReport_);
        } else {
            actions_->insertWidget(actions_->indexOf(copy_), more);
            // The level and section pickers move up next to it; the search box is the page's incident focus.
            actions_->insertWidget(actions_->indexOf(more), severity_);
            actions_->insertWidget(actions_->indexOf(more), sections_);
        }
        more_ = more;
    }
    for (QPushButton *b : {preview_, pin_, compare_, archive_, crossBoot_, evidence_}) b->setVisible(!compact);
    if (more_) more_->setVisible(compact);
    search_->setVisible(!compact);
    about_->setVisible(!compact && !report_.about.isEmpty() && hasReport_);
    headline_->setToolTip(compact ? report_.about : QString());
    filterReport();
}

void DiagReportView::filterReport() {
    if (!hasReport_) return;
    const QString needle = search_->text().trimmed();
    const int level = severity_->currentData().toInt();
    int visibleFindings = 0, visibleRows = 0, allRows = 0;
    for (QWidget *w : findingWidgets_) {
        const bool match = (level < 0 || w->property("diagLevel").toInt() == level)
            && w->property("diagSearch").toString().contains(needle, Qt::CaseInsensitive);
        w->setVisible(match);
        visibleFindings += match;
    }
    // Keep tables, notes and limits available even when all findings are filtered out.
    for (QTreeWidget *tree : tables_) {
        int visible = 0;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            auto *item = tree->topLevelItem(i);
            bool match = needle.isEmpty();
            for (int c = 0; c < tree->columnCount() && !match; ++c)
                match = item->text(c).contains(needle, Qt::CaseInsensitive);
            item->setHidden(!match);
            visibleRows += match;
            visible += match;
            ++allRows;
        }
        int rowH = tree->fontMetrics().height() + 8;
        if (theme::experimentalEnabled()) {  // the row as drawn: no empty strip under the last one
            tree->ensurePolished();
            tree->doItemsLayout();
            if (const int drawn = tree->sizeHintForRow(0); drawn > 0) rowH = drawn;
        }
        tree->setFixedHeight(rowH * qBound(1, visible, tree->property("mostRows").toInt()) + (tree->isHeaderHidden() ? 0 : tree->header()->sizeHint().height())
                             + 2 * tree->frameWidth() + 4 + tree->horizontalScrollBar()->sizeHint().height());
    }
    filterInfo_->setText(tr("Showing %1/%2 findings and %3/%4 table rows. Export includes the full report.")
        .arg(visibleFindings).arg(findingWidgets_.size()).arg(visibleRows).arg(allRows));
    if (compact_) filterInfo_->setVisible(visibleFindings < findingWidgets_.size() || visibleRows < allRows);
}
