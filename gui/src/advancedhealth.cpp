#include "pagerefresh.h"
#include "glyphs.h"
#include "advancedhealth.h"
#include "consolelog.h"

#include "advanceddiagnostics.h"
#include "componentreports.h"
#include "diagnostictools.h"
#include "diagreportview.h"
#include "diagsources.h"
#include "eventinfo.h"
#include "healthcenter.h"
#include "monitorstatus.h"
#include "evidencereports.h"
#include "pageparts.h"
#include "privileged.h"
#include "ryzentab.h"
#include "systemdiagnostics.h"
#include "theme.h"
#include "healthboard.h"
#include "workspacestate.h"
#include "toolcatalog.h"

#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QListWidget>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QScrollBar>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTextBrowser>
#include <QThreadPool>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>

namespace {

const QList<std::pair<const char *, const char *>> &features() {
    static const QList<std::pair<const char *, const char *>> f = {
        {"H18", QT_TRANSLATE_NOOP("AdvancedHealthPage", "Guided triage: start here")},
        {"H01", QT_TRANSLATE_NOOP("AdvancedHealthPage", "Boot Regression Detective")},
        {"H06", QT_TRANSLATE_NOOP("AdvancedHealthPage", "NVMe Deep Health")},
        {"H10", QT_TRANSLATE_NOOP("AdvancedHealthPage", "USB Stability Watch")},
        {"H12", QT_TRANSLATE_NOOP("AdvancedHealthPage", "Sleep / Resume Failure Matrix")},
        {"H13", QT_TRANSLATE_NOOP("AdvancedHealthPage", "CO Evidence Cross-Link")},
        {"H15", QT_TRANSLATE_NOOP("AdvancedHealthPage", "Pre-crash Coverage Inspector")},
        {"H16", QT_TRANSLATE_NOOP("AdvancedHealthPage", "GPU Memory Reliability")},
        {"H17", QT_TRANSLATE_NOOP("AdvancedHealthPage", "Incident notebook")}};
    return f;
}

QHash<int, evidencereports::CoreRef> coreMap() {
    QHash<int, evidencereports::CoreRef> map;
    if (!diagsrc::read(QStringLiteral("/proc/cpuinfo"), 4096).contains(QStringLiteral("AuthenticAMD"))) return map;
    const ryzen::Layout l = ryzen::detect();
    for (auto it = l.cores.cbegin(); it != l.cores.cend(); ++it)
        for (int slot = 0; slot < it.value().size(); ++slot)
            for (int cpu : it.value()[slot].cpus) map.insert(cpu, {it.key(), slot, l.l3Kib.value(it.key())});
    return map;
}

// The stored statuses stay English (the note file is shared across languages); shown translated.
[[maybe_unused]] const char *const STATUS_NAMES[] = {
    QT_TRANSLATE_NOOP("AdvancedHealthPage", "New"), QT_TRANSLATE_NOOP("AdvancedHealthPage", "Investigating"),
    QT_TRANSLATE_NOOP("AdvancedHealthPage", "Monitoring"), QT_TRANSLATE_NOOP("AdvancedHealthPage", "Resolved"),
    QT_TRANSLATE_NOOP("AdvancedHealthPage", "Reopened")};
QString statusLabel(const QString &s) { return QCoreApplication::translate("AdvancedHealthPage", s.toUtf8().constData()); }

/// The name a check is shown under in the preset editor.
QString checkLabel(const QString &code) {
    static const QHash<QString, const char *> evidence = {
        {"H02", QT_TRANSLATE_NOOP("HealthEvidencePage", "Machine Checks")}, {"H19", QT_TRANSLATE_NOOP("HealthEvidencePage", "Kernel")},
        {"H23", QT_TRANSLATE_NOOP("HealthEvidencePage", "Memory")}, {"H20", QT_TRANSLATE_NOOP("HealthEvidencePage", "Storage")},
        {"H05", QT_TRANSLATE_NOOP("HealthEvidencePage", "File Systems")}, {"H04", QT_TRANSLATE_NOOP("HealthEvidencePage", "NVIDIA Xid")},
        {"H21", QT_TRANSLATE_NOOP("HealthEvidencePage", "AMD / Intel GPU")}, {"H22", QT_TRANSLATE_NOOP("HealthEvidencePage", "Thermal & Power")},
        {"H24", QT_TRANSLATE_NOOP("HealthEvidencePage", "USB")}};
    for (const auto &[c, name] : features())
        if (QLatin1String(c) == code) return QCoreApplication::translate("AdvancedHealthPage", name);
    if (evidence.contains(code)) return QCoreApplication::translate("HealthEvidencePage", evidence.value(code));
    for (const healthcenter::Feature &f : healthcenter::features())
        if (QLatin1String(f.code) == code) return QCoreApplication::translate("healthcenter", f.name);
    return code;
}

}  // namespace

namespace investigations {

QStringList opsFor(const QString &code) {
    if (healthcenter::isFeature(code)) return healthcenter::opsFor(code);
    QStringList ops;
    if (QStringList{"H01", "H12", "H13", "H15"}.contains(code)) ops << QStringLiteral("boots");
    if (QStringList{"H02", "H03", "H04", "H05", "H09", "H13", "H16", "H19", "H20", "H21", "H22", "H23", "H24", "H25", "H26"}.contains(code))
        ops << QStringLiteral("diagnostics");
    if (code == QStringLiteral("H06")) ops << QStringLiteral("nvme_deep");
    return ops;
}

diag::Report reportFor(const QString &code, const QHash<QString, QJsonObject> &d) {
    namespace ad = advanceddiagnostics;
    namespace er = evidencereports;
    const QJsonArray boots = d.value(QStringLiteral("boots")).value(QStringLiteral("boots")).toArray();
    const QJsonObject ev = d.value(QStringLiteral("diagnostics"));
    // Health Center checks (HC01 … HC55): the caller passes the GUI's own collection state as "monitor".
    if (healthcenter::isFeature(code)) return healthcenter::report(code, healthcenter::sourcesFromSystem(code, d));
    if (code == QStringLiteral("H01")) return ad::bootRegression(boots, ad::legacyVersions(), ad::currentVersions());
    if (code == QStringLiteral("H02")) return er::mceAtlas(ev, coreMap());
    if (code == QStringLiteral("H03")) return er::aerDelta(ev, diagsrc::loadJson(diagsrc::dataDir() + QStringLiteral("/aer-last-sample.json")));
    if (code == QStringLiteral("H04")) return er::xidCases(ev);
    if (code == QStringLiteral("H05")) return er::fsGuard(ev, er::fsVolumes(ev), diagsrc::savedEvents());
    if (code == QStringLiteral("H06")) return ad::nvmeHealth(d.value(QStringLiteral("nvme_deep")));
    if (code == QStringLiteral("H09")) return er::radioLedger(ev, diagsrc::savedEvents());
    if (code == QStringLiteral("H10")) return ad::usbStability(diagsrc::savedKernel(), ad::usbPresent());
    if (code == QStringLiteral("H12")) return ad::sleepMatrix(ad::sleepInputsFromSystem(), boots);
    if (code == QStringLiteral("H13")) return ad::coCrossLink(ad::coRecordsFromSystem(), boots, ev);
    if (code == QStringLiteral("H15")) return ad::flightCoverage(boots);
    if (code == QStringLiteral("H16")) return ad::gpuMemory(ev, ad::nvidiaGpus(), {});
    // This Boot's component tabs: the scan's kernel-log records of the component, and its sysfs state now.
    namespace cr = componentreports;
    if (code == QStringLiteral("H19")) return cr::kernel(ev, cr::kernelState());
    if (code == QStringLiteral("H20")) return cr::storage(ev, cr::storageState());
    if (code == QStringLiteral("H21")) return cr::gpu(ev, cr::drmCards());
    if (code == QStringLiteral("H22")) return cr::power(ev, cr::powerState());
    if (code == QStringLiteral("H23")) return cr::memory(ev, cr::memoryState());
    if (code == QStringLiteral("H24")) return cr::usb(ev);
    if (code == QStringLiteral("H25")) return cr::audio(ev, diagsrc::read(QStringLiteral("/proc/asound/cards")));
    if (code == QStringLiteral("H26")) return cr::firmware(ev);
    if (code == QStringLiteral("S06")) return diagnostictools::nvidiaParams();
    return systemdiagnostics::byCode(code);
}

void fetch(QObject *ctx, const QStringList &ops, std::function<void(QHash<QString, QJsonObject>, QStringList)> done) {
    struct State { QStringList left; QHash<QString, QJsonObject> got; QStringList failed; std::function<void(QHash<QString, QJsonObject>, QStringList)> done; };
    auto st = std::make_shared<State>(State{ops, {}, {}, std::move(done)});
    auto step = std::make_shared<std::function<void()>>();
    *step = [ctx, st, weak = std::weak_ptr(step)] {
        if (st->left.isEmpty()) { st->done(std::move(st->got), std::move(st->failed)); return; }
        const QString op = st->left.takeFirst();
        // nvme-cli runs twice per controller (up to 8): its own, longer limit.
        privileged::run(privileged::helperPath(QStringLiteral("health-reader")), QJsonObject{{"op", op}}, ctx,
                        [st, step = weak.lock(), op](const privileged::Result &r) {
            if (r.ok()) st->got.insert(op, r.json);
            else st->failed << QStringLiteral("%1: %2").arg(op, r.message());
            (*step)();
        }, op == QStringLiteral("nvme_deep") ? 90000 : 30000);
    };
    (*step)();
}

}  // namespace investigations

AdvancedHealthPage::AdvancedHealthPage(QWidget *parent) : QWidget(parent) {
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(8, 7, 8, 7);
    auto *top = new QHBoxLayout;
    section_ = new QComboBox;
    section_->setObjectName(QStringLiteral("healthCheckGroup"));
    section_->setAccessibleName(tr("Check group"));
    section_->addItem(tr("By symptom"), QStringLiteral("guided"));
    section_->addItem(tr("Incident notebook"), QStringLiteral("notebook"));
    section_->addItem(tr("Special checks"), QStringLiteral("special"));
    using HS = healthcenter::Section;
    for (HS section : {HS::Incidents, HS::Diagnostics, HS::HardwareHealth, HS::PowerSleep, HS::History, HS::Maintenance})
        section_->addItem(healthcenter::sectionName(section), QString::number(int(section)));
    section_->addItem(tr("Presets"), QStringLiteral("presets"));
    glyphs::items(section_, {"lens", "note", "star", "notice", "checklist", "overview", "moon", "history", "wrench", "save"});
    // Experimental: alone in its row the group picker stands in the middle.
    if (theme::experimentalEnabled()) section_->setFixedWidth(230);
    top->addWidget(section_);
    feature_ = new QComboBox;
    feature_->setObjectName(QStringLiteral("healthCheck"));
    feature_->setAccessibleName(tr("Check"));
    feature_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    feature_->setMinimumContentsLength(12);
    top->addWidget(feature_, 1);
    category_ = new QComboBox;
    category_->setAccessibleName(tr("Symptom"));
    category_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    category_->setMinimumContentsLength(12);
    for (const auto &c : advanceddiagnostics::triageCategories())
        category_->addItem(QCoreApplication::translate("advanceddiagnostics", c.shortLabel), c.key);
    glyphs::items(category_, {"card", "cores", "bug", "disk", "wifi", "moon", "usb"});
    top->addWidget(category_, 1);
    scan_ = new QPushButton(tr("Run"));
    glyphs::button(scan_, "play");
    top->addWidget(scan_);
    const bool studio = theme::experimentalEnabled();
    if (!studio) v->addLayout(top);
    auto *actions = new QHBoxLayout;
    gpuQuery_ = new QPushButton(tr("Query ECC (wakes the GPU)"));
    glyphs::button(gpuQuery_, "card");
    gpuQuery_->setToolTip(tr("Runs nvidia-smi -q -d ECC,ROW_REMAPPER,PAGE_RETIREMENT. A sleeping dGPU is woken for it."));
    actions->addWidget(gpuQuery_);
    hcAction_ = new QPushButton;
    actions->addWidget(hcAction_);
    newPreset_ = new QPushButton(tr("Save preset…"));
    glyphs::button(newPreset_, "save");
    newPreset_->setToolTip(tr("Saves a set of read-only checks that run together with one click."));
    actions->addWidget(newPreset_);
    deletePreset_ = new QPushButton(tr("Delete preset"));
    glyphs::button(deletePreset_, "trash");
    actions->addWidget(deletePreset_);
    actions->addStretch();
    if (!studio) v->addLayout(actions);
    message_ = new QLabel;
    message_->setWordWrap(true);
    message_->setProperty("role", "muted");
    v->addWidget(message_);
    related_ = new QPushButton(tr("Where to look next"));
    glyphs::button(related_, "lens");
    related_->setMenu(new QMenu(related_));
    related_->hide();
    actions->insertWidget(0, related_);
    // A symptom's report replaces the symptoms: this leads back to them.
    // Experimental keeps the symptoms over the report.
    if (!studio) {
        allSymptoms_ = new QPushButton(tr("All symptoms"));
        allSymptoms_->setObjectName(QStringLiteral("healthAllSymptoms"));
        glyphs::button(allSymptoms_, "undo");
        allSymptoms_->hide();
        connect(allSymptoms_, &QPushButton::clicked, this, &AdvancedHealthPage::updateMode);
    }
    if (studio) {
        // One row: which check and its Run key in the middle, what belongs to a finished one after them.
        using namespace pageparts;
        for (QComboBox *box : {feature_, category_}) box->setMinimumWidth(320);
        auto *pick = strip({section_, feature_, category_, scan_});
        auto *aside = strip({related_, gpuQuery_, hcAction_, newPreset_, deletePreset_});
        delete top;
        delete actions;
        v->insertWidget(0, (new ActionBar(nullptr, pick, aside))->bare(HEAD_ROW));
        message_->setAlignment(Qt::AlignCenter);
        scan_->setObjectName(QStringLiteral("btnAccent"));
    } else {
        actions->insertWidget(0, allSymptoms_);
    }

    stack_ = new QStackedWidget;
    view_ = new DiagReportView;
    view_->setCompact(true);  // snapshot, history and evidence tools behind one "More…" menu
    connect(view_, &DiagReportView::showBoots, this, &AdvancedHealthPage::showBoots);
    stack_->addWidget(view_);

    auto *start = new QScrollArea;
    start->setWidgetResizable(true);
    start->setFrameShape(QFrame::NoFrame);
    if (studio) {
        // The symptoms around the question; each of them runs its check.
        const auto symptoms = advanceddiagnostics::triageCategories();
        static constexpr const char *pictures[] = {"card", "cores", "bug", "disk", "wifi", "moon", "usb"};  // triageCategories()
        QList<std::pair<QString, QString>> subjects;
        for (const auto &c : symptoms)
            subjects.append({QString::fromLatin1(pictures[std::min<int>(int(subjects.size()), 6)]), QCoreApplication::translate("advanceddiagnostics", c.shortLabel)});
        deck_ = new healthboard::Deck(subjects, tr("What is happening?"),
            tr("Select a symptom to check existing records. These checks leave settings unchanged and let a sleeping GPU stay asleep."), nullptr);
        for (int i = 0; i < symptoms.size(); ++i) {
            auto *cell = deck_->cells().at(i);
            cell->setCheckable(true);
            cell->setToolTip(QCoreApplication::translate("advanceddiagnostics", symptoms.at(i).label));
            connect(cell, &QPushButton::clicked, this, [this, key = symptoms.at(i).key] { startTriage(key); });
        }
        // Under them the report, at the height it has on This boot.
        auto *page = new QWidget;
        auto *column = new QVBoxLayout(page);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(theme::GAP_S);
        auto *panel = new QFrame;
        panel->setObjectName(QStringLiteral("healthRail"));
        panel->setMinimumHeight(270);
        auto *inside = new QVBoxLayout(panel);
        inside->setContentsMargins(16, 10, 16, 10);
        inside->setSpacing(theme::GAP_S);
        inside->addWidget(stack_, 1);
        inside->addWidget(message_);
        column->addWidget(deck_);
        column->addWidget(panel, 1);
        start->setWidget(page);
        pageparts::even(start);
        v->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);
        v->setSpacing(theme::GAP_S);
        v->addWidget(start, 1);
    } else {
    auto *panel = new QWidget;
    auto *choices = new QVBoxLayout(panel);
    choices->setSpacing(10);
    auto *title = new QLabel(tr("What is happening?"));
    auto font = title->font();
    font.setBold(true);
    font.setPointSize(font.pointSize() + 3);
    title->setFont(font);
    title->setProperty("role", "heading");
    choices->addWidget(title);
    auto *hint = new QLabel(tr("Select a symptom to check existing records. These checks leave settings unchanged and let a sleeping GPU stay asleep."));
    hint->setWordWrap(true);
    hint->setProperty("tone", "muted");
    choices->addWidget(hint);
    // Two buttons per row on a four-column grid (each spans two), so an odd last button sits centred.
    auto *grid = new QGridLayout;
    for (int column = 0; column < 4; ++column) grid->setColumnStretch(column, 1);
    const auto categories = advanceddiagnostics::triageCategories();
    int index = 0;
    for (const auto &c : categories) {
        auto *button = new QPushButton(QCoreApplication::translate("advanceddiagnostics", c.shortLabel));
        button->setToolTip(QCoreApplication::translate("advanceddiagnostics", c.label));
        button->setCursor(Qt::PointingHandCursor);
        button->setMinimumHeight(42);
        connect(button, &QPushButton::clicked, this, [this, key = c.key] { startTriage(key); });
        const bool lastAlone = index == categories.size() - 1 && index % 2 == 0;
        grid->addWidget(button, index / 2, lastAlone ? 1 : (index % 2) * 2, 1, 2);
        ++index;
    }
    choices->addLayout(grid);
    choices->addStretch();
    start->setWidget(panel);
    symptoms_ = start;
    stack_->addWidget(symptoms_);
    }
    // H17: incidents on the left, what one means and its note on the right.
    incidentPage_ = new QWidget;
    auto *ih = new QVBoxLayout(incidentPage_);
    ih->setContentsMargins(0, 0, 0, 0);
    auto *filterRow = new QHBoxLayout;
    incidentFilter_ = new QComboBox;
    incidentFilter_->addItem(tr("Open incidents"), QStringLiteral("open"));
    incidentFilter_->addItem(tr("All incidents"), QStringLiteral("all"));
    filterRow->addWidget(new QLabel(tr("Show:")));
    filterRow->addWidget(incidentFilter_);
    incidentSearch_ = new QLineEdit;
    incidentSearch_->setClearButtonEnabled(true);
    incidentSearch_->setPlaceholderText(tr("Search saved incidents…"));
    filterRow->addWidget(incidentSearch_, 1);
    ih->addLayout(filterRow);
    incidentCount_ = new QLabel;
    incidentCount_->setProperty("role", "muted");
    ih->addWidget(incidentCount_);
    auto *split = new QSplitter(Qt::Horizontal);
    incidents_ = new QTreeWidget;
    incidents_->setHeaderLabels({tr("When"), tr("Kind"), tr("Event"), tr("Status"), tr("Reviewed"), tr("Family")});
    incidents_->setRootIsDecorated(false);
    incidents_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    incidents_->setAlternatingRowColors(true);
    incidents_->setUniformRowHeights(true);
    split->addWidget(incidents_);
    auto *right = new QWidget;
    auto *rv = new QVBoxLayout(right);
    rv->setContentsMargins(6, 0, 0, 0);
    incidentInfo_ = new QTextBrowser;
    incidentInfo_->setOpenLinks(false);
    rv->addWidget(incidentInfo_, 1);
    auto *srow = new QHBoxLayout;
    incidentStatus_ = new QComboBox;
    for (const QString &s : advanceddiagnostics::incidentStatuses()) incidentStatus_->addItem(statusLabel(s), s);
    srow->addWidget(new QLabel(tr("Status:")));
    srow->addWidget(incidentStatus_, 1);
    rv->addLayout(srow);
    note_ = new QPlainTextEdit;
    note_->setPlaceholderText(tr("Your notes: what you tried, what changed, what happened next (max 2000 characters). Kept privately; the kernel log is not touched."));
    note_->setMinimumHeight(note_->fontMetrics().height() * 4);
    rv->addWidget(note_);
    draftInfo_ = new QLabel;
    draftInfo_->setWordWrap(true);
    draftInfo_->setProperty("role", "muted");
    rv->addWidget(draftInfo_);
    auto *saveRow = new QHBoxLayout;
    incidentReportButton_ = new QPushButton(tr("Open full report"));
    glyphs::button(incidentReportButton_, "note");
    incidentReportButton_->setToolTip(tr("The incident with its explanation, kernel lines, sensor history, configuration, note and related findings, "
                                         "as a report you can copy or save (with a preview that masks private details)."));
    saveRow->addWidget(incidentReportButton_);
    saveRow->addStretch(1);
    save_ = new QPushButton(tr("Save note"));
    glyphs::button(save_, "save");
    saveRow->addWidget(save_);
    rv->addLayout(saveRow);
    auto *storeRow = new QHBoxLayout;
    storeInfo_ = new QLabel;
    storeInfo_->setWordWrap(true);
    storeInfo_->setProperty("role", "muted");
    storeRow->addWidget(storeInfo_, 1);
    auto *manage = new QPushButton(tr("Manage incidents"));
    glyphs::button(manage, "sliders");
    auto *menu = new QMenu(manage);
    menu->setToolTipsVisible(true);
    manage->setMenu(menu);
    auto *review = menu->addAction(tr("Mark selected reviewed"));
    review->setToolTip(tr("Marks the selected incidents reviewed. Their status, note and severity stay as they are."));
    auto *family = menu->addAction(tr("Mark family reviewed"));
    family->setToolTip(tr("Marks every listed incident of the selected incident's error family reviewed."));
    menu->addSeparator();
    auto *archive = menu->addAction(tr("Archive resolved"));
    archive->setToolTip(tr("Moves the notes of resolved incidents to a separate archive file, freeing room in the note store."));
    auto *remove = menu->addAction(tr("Delete note"));
    storeRow->addWidget(manage);
    rv->addLayout(storeRow);
    split->addWidget(right);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    workspace::rememberSplitter(split, workspace::key(theme::experimentalEnabled(),
                                                       QStringLiteral("health/incidents/splitter")));
    ih->addWidget(split, 1);
    stack_->addWidget(incidentPage_);
    new PageRefresh(incidentPage_, this, [this] { refreshIncidents(); });
    if (!studio) v->addWidget(stack_, 1);

    connect(section_, &QComboBox::currentIndexChanged, this, [this] { populateChecks(); });
    connect(category_, &QComboBox::currentIndexChanged, this, [this] {
        if (feature_->currentData().toString() != QStringLiteral("H18")) return;
        related_->hide();
        message_->clear();
        view_->setMessage(tr("Press Run to check the selected symptom."));
    });
    connect(feature_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { updateMode(); });
    connect(scan_, &QPushButton::clicked, this, [this] { run(); });
    connect(gpuQuery_, &QPushButton::clicked, this, [this] { activeGpuQuery(); });
    connect(incidents_, &QTreeWidget::currentItemChanged, this, [this] { selectIncident(); });
    connect(incidentFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { refreshIncidents(); });
    connect(save_, &QPushButton::clicked, this, [this] { saveNote(); });
    connect(review, &QAction::triggered, this, [this] { markReviewed(false); });
    connect(family, &QAction::triggered, this, [this] { markReviewed(true); });
    connect(remove, &QAction::triggered, this, [this] {
        QTreeWidgetItem *it = incidents_->currentItem();
        if (!it || it->isHidden()) return;
        const QString key = it->data(0, Qt::UserRole).toString();
        if (QMessageBox::question(this, tr("Delete note"), tr("Delete the selected incident note and its draft?"),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        const QString err = advanceddiagnostics::deleteIncidentNote(key);
        message_->setText(err.isEmpty() ? tr("Note deleted.") : tr("Not deleted: %1").arg(err));
        if (err.isEmpty()) {
            drafts_.remove(key);
            // Do not let the pending list refresh stash the just-deleted text again.
            if (loadedIncident_ == key) {
                loadedIncident_.clear();
                selectIncident();
            }
            refreshIncidents();
        }
    });
    connect(archive, &QAction::triggered, this, [this] {
        int moved = 0;
        const QString err = advanceddiagnostics::archiveResolvedIncidents(&moved);
        message_->setText(!err.isEmpty() ? tr("Not archived: %1").arg(err)
                          : moved ? tr("%n resolved note(s) moved to the archive.", nullptr, moved) : tr("No resolved note to archive."));
        if (err.isEmpty() && moved) refreshIncidents();
    });
    connect(hcAction_, &QPushButton::clicked, this, &AdvancedHealthPage::hcAction);
    connect(newPreset_, &QPushButton::clicked, this, &AdvancedHealthPage::newPreset);
    connect(deletePreset_, &QPushButton::clicked, this, [this] {
        const QString code = feature_->currentData().toString();
        if (!code.startsWith(QStringLiteral("PRESET:"))) return;
        const QString err = healthcenter::deletePreset(code.mid(7));
        if (err.isEmpty()) refreshPresets();
        message_->setText(err.isEmpty() ? tr("Preset deleted.") : tr("Not deleted: %1").arg(err));
    });
    connect(incidentReportButton_, &QPushButton::clicked, this, &AdvancedHealthPage::openIncidentReport);
    connect(incidentSearch_, &QLineEdit::textChanged, this, &AdvancedHealthPage::filterIncidents);
    connect(note_, &QPlainTextEdit::textChanged, this, &AdvancedHealthPage::updateDraftInfo);
    connect(incidentStatus_, &QComboBox::currentIndexChanged, this, &AdvancedHealthPage::updateDraftInfo);
    populateChecks();
}

void AdvancedHealthPage::populateChecks(const QString &preferred) {
    const QSignalBlocker blocker(feature_);
    const QString previous = feature_->currentData().toString();
    if (!previous.isEmpty() && !previous.startsWith(QStringLiteral("PRESET:"))) presetSeed_ = previous;
    feature_->clear();
    const QString group = section_->currentData().toString();
    if (group == QStringLiteral("presets")) {
        for (const auto &p : healthcenter::presets())
            feature_->addItem(p.name, QStringLiteral("PRESET:") + p.name);
    } else if (group == QStringLiteral("guided") || group == QStringLiteral("notebook") || group == QStringLiteral("special")) {
        for (const auto &[code, name] : features()) {
            const QString id = QString::fromLatin1(code);
            const QString kind = id == QStringLiteral("H18") ? QStringLiteral("guided")
                               : id == QStringLiteral("H17") ? QStringLiteral("notebook") : QStringLiteral("special");
            if (kind == group) feature_->addItem(tr(name), id);
        }
    } else {
        for (const auto &f : healthcenter::features())
            if (int(f.section) == group.toInt())
                feature_->addItem(QCoreApplication::translate("healthcenter", f.name), QString::fromLatin1(f.code));
    }
    const int at = feature_->findData(preferred);
    if (at >= 0) feature_->setCurrentIndex(at);
    updateMode();
}

// Keep late reports tied to the selection that requested them, including ECC and incident exports.
void AdvancedHealthPage::setBusy(bool busy) {
    busy_ = busy;
    for (auto *box : {section_, feature_, category_}) box->setEnabled(!busy);
    for (auto *button : {scan_, newPreset_, deletePreset_, hcAction_}) button->setEnabled(!busy);
}

void AdvancedHealthPage::updateMode() {
    const QString code = feature_->currentData().toString();
    const bool incidents = code == QStringLiteral("H17");
    if (!incidents) { ++incidentGeneration_; ++incidentReportGeneration_; }  // discard notebook responses after switching checks
    incidentReport_ = false;
    const bool guided = code == QStringLiteral("H18");
    feature_->setVisible(!guided && !incidents && !code.isEmpty());
    feature_->setToolTip(feature_->currentText());
    scan_->setVisible(!guided && !code.isEmpty());
    newPreset_->setVisible(section_->currentData().toString() == QStringLiteral("presets"));
    stack_->setCurrentWidget(guided && symptoms_ ? symptoms_ : incidents ? incidentPage_ : static_cast<QWidget *>(view_));
    if (deck_) deck_->setVisible(guided);
    markSymptom(-1);
    hcAction_->setVisible(code == QStringLiteral("HC45") || code == QStringLiteral("HC47"));
    hcAction_->setText(code == QStringLiteral("HC45") ? tr("Add maintenance…") : tr("Mark as checked"));
    hcAction_->setToolTip(code == QStringLiteral("HC45") ? tr("Records a fan cleaning, new thermal paste or a replaced part with its date.")
                                                         : tr("Keeps the current BIOS, kernel, drivers and settings; later changes are listed here."));
    deletePreset_->setVisible(code.startsWith(QStringLiteral("PRESET:")));
    category_->hide();
    gpuQuery_->setVisible(code == QStringLiteral("H16"));
    gpuQuery_->setEnabled(false);  // after the passive part has run
    related_->setVisible(false);
    if (allSymptoms_) allSymptoms_->hide();
    scan_->setText(incidents ? tr("Reload") : tr("Run"));
    message_->clear();
    if (guided && deck_) view_->setMessage(QCoreApplication::translate("DiagnosticsPage", "Choose a symptom or run a specific check using saved records."));
    if (!incidents && !guided) view_->setMessage(code.isEmpty() ? tr("Save a preset to run several checks together.")
                                                     : tr("Press Run to read the sources of this investigation."));
}

void AdvancedHealthPage::run() {
    if (busy_) return;
    const QString code = feature_->currentData().toString();
    if (code.isEmpty()) return;
    if (code == QStringLiteral("H17")) {
        if (incidentReport_) {  // back from an incident's full report
            incidentReport_ = false;
            stack_->setCurrentWidget(incidentPage_);
            scan_->setText(tr("Reload"));
            return; // visibility observer reloads the notebook
        }
        refreshIncidents();
        return;
    }
    QStringList codes{code};
    QString label;
    const bool preset = code.startsWith(QStringLiteral("PRESET:"));
    if (code == QStringLiteral("H18")) {
        for (const advanceddiagnostics::TriageCategory &c : advanceddiagnostics::triageCategories())
            if (c.key == category_->currentData().toString()) { codes = c.checks; label = category_->currentText(); }
    } else if (preset) {
        codes.clear();
        for (const healthcenter::Preset &p : healthcenter::presets())
            if (p.name == code.mid(7)) { codes = p.codes; label = p.name; }
        if (codes.isEmpty()) { refreshPresets(); message_->setText(tr("This preset no longer exists.")); return; }
    }
    QStringList ops;
    for (const QString &c : codes) for (const QString &op : investigations::opsFor(c)) if (!ops.contains(op)) ops << op;
    setBusy(true);
    if (code == QStringLiteral("H18")) {
        category_->setVisible(!deck_);
        scan_->setVisible(!deck_);
        stack_->setCurrentWidget(view_);
        markSymptom(category_->currentIndex());
    }
    related_->hide();
    view_->setMessage(tr("Reading…"));
    message_->setText(ops.isEmpty() ? QString() : tr("Reading %1 through health-reader (read-only)…").arg(ops.join(QStringLiteral(", "))));
    investigations::fetch(this, ops, [this, code, codes, label, preset](QHash<QString, QJsonObject> data, const QStringList &failed) {
        // Health Center checks also read this session's collection state (GUI thread only).
        if (std::any_of(codes.cbegin(), codes.cend(), [](const QString &c) { return healthcenter::isFeature(c); }))
            data.insert(QStringLiteral("monitor"), monitorstatus::toJson());
        // B5: the reports read saved logs, sysfs and (S18) the kernel config through zcat, and some walk
        // thousands of lines: built on a worker, shown on the GUI thread.
        QPointer<AdvancedHealthPage> self(this);
        const QString category = category_->currentData().toString();
        QThreadPool::globalInstance()->start([self, code, codes, label, data, failed, category, preset] {
            diag::Report report;
            if (code == QStringLiteral("H18") || preset) {
                QList<diag::Report> reports;
                std::optional<healthcenter::Sources> common;
                for (const QString &c : codes) {
                    if (healthcenter::isFeature(c)) {
                        if (!common) common = healthcenter::commonSourcesFromSystem(data);
                        reports << healthcenter::report(c, healthcenter::sourcesForCheck(c, *common));
                    } else {
                        reports << (c == QStringLiteral("S18") ? systemdiagnostics::kernelDeps(systemdiagnostics::kernelConfig(), diagsrc::savedKernel())
                                                               : investigations::reportFor(c, data));
                    }
                }
                report = advanceddiagnostics::triage(label, reports);
            } else {
                report = code == QStringLiteral("S18") ? systemdiagnostics::kernelDeps(systemdiagnostics::kernelConfig(), diagsrc::savedKernel())
                                                       : investigations::reportFor(code, data);
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, code, category, data, failed, report] {
                if (self) self->present(code, category, data, failed, report);
            }, Qt::QueuedConnection);
        });
    });
}

void AdvancedHealthPage::present(const QString &code, const QString &category, const QHash<QString, QJsonObject> &data,
                                 const QStringList &failed, const diag::Report &report) {
    setBusy(false);
    lastEvidence_ = data.value(QStringLiteral("diagnostics"));
    view_->setReport(report);
    if (allSymptoms_) allSymptoms_->setVisible(code == QStringLiteral("H18"));
    if (code == QStringLiteral("H18")) showRelated(toolcatalog::relatedFor(category));
    // H01 counts faults per boot: the boots and their fault kinds are on Boot History.
    else if (code == QStringLiteral("H01")) showRelated({"page:boot", "page:monitor", "page:curves"});
    gpuQuery_->setEnabled(code == QStringLiteral("H16"));
    QStringList reasons;  // each without its own full stop: the list and the format add the punctuation
    for (QString reason : failed) {
        while (reason.endsWith(QLatin1Char('.'))) reason.chop(1);
        reasons << reason;
    }
    const QString unavailable = reasons.join(QStringLiteral("; "));
    message_->setText(failed.isEmpty() ? QString() : tr("Not available: %1. The report says Unknown where that data was needed.").arg(unavailable));
}

void AdvancedHealthPage::startTriage(const QString &category) {
    if (busy_) {
        message_->setText(tr("A check is still running. Choose the symptom again when it finishes."));
        markSymptom(symptom_);  // the press has switched its key
        return;
    }
    const int c = category_->findData(category);
    if (c < 0) return;
    section_->setCurrentIndex(section_->findData(QStringLiteral("guided")));
    category_->setCurrentIndex(c);
    run();
}

/// Experimental: the key of the symptom whose report is shown stays pressed. -1 = none.
void AdvancedHealthPage::markSymptom(int index) {
    symptom_ = index;
    if (deck_) for (int i = 0; i < deck_->cells().size(); ++i) deck_->cells().at(i)->setChecked(i == index);
}

void AdvancedHealthPage::showCheck(healthcenter::Section section, const QString &code) {
    if (busy_) return;
    section_->setCurrentIndex(section_->findData(QString::number(int(section))));
    feature_->setCurrentIndex(feature_->findData(code));
}

void AdvancedHealthPage::showRelated(const QStringList &targets) {
    auto *menu = related_->menu();
    menu->clear();
    for (const QString &target : targets) {
        QString name = targetLabel_ ? targetLabel_(target) : QString();
        if (name.isEmpty()) continue;
        if (target.startsWith(QLatin1String("tool:"))) {
            const auto notes = toolcatalog::badges(toolcatalog::tool(target.mid(5)).flags);
            if (!notes.isEmpty()) name += QStringLiteral(" · ") + notes.join(QStringLiteral(" · "));
        }
        menu->addAction(name.replace(QLatin1Char('&'), QStringLiteral("&&")), this,
                        [this, target] { Q_EMIT openTarget(target); });
    }
    related_->setVisible(!menu->isEmpty());
}

void AdvancedHealthPage::activeGpuQuery() {
    if (feature_->currentData().toString() != QStringLiteral("H16") || busy_) return;
    QString exe = QStandardPaths::findExecutable(QStringLiteral("nvidia-smi"));
    if (exe.isEmpty()) exe = QStandardPaths::findExecutable(QStringLiteral("nvidia-smi"), {QStringLiteral("/opt/bin"), QStringLiteral("/usr/bin")});
    if (exe.isEmpty()) { message_->setText(tr("nvidia-smi is not installed.")); return; }
    setBusy(true);
    gpuQuery_->setEnabled(false);
    message_->setText(tr("Asking the driver (this wakes the GPU)…"));
    auto *p = new QProcess(this);
    consolelog::watch(p);
    p->setProcessChannelMode(QProcess::MergedChannels);
    QPointer<QProcess> guard(p);
    auto finish = [this, p](const QString &out, bool ok) {
        setBusy(false);
        gpuQuery_->setEnabled(true);
        view_->setReport(advanceddiagnostics::gpuMemory(lastEvidence_, advanceddiagnostics::nvidiaGpus(), ok ? out : QString()));
        message_->setText(ok ? QString() : tr("nvidia-smi failed or timed out; ECC state unknown."));
        p->deleteLater();
    };
    connect(p, &QProcess::finished, this, [p, finish](int code, QProcess::ExitStatus st) {
        const bool ok = st == QProcess::NormalExit && code == 0 && !p->property("timedOut").toBool();
        finish(QString::fromUtf8(p->readAll().left(64 * 1024)), ok);
    });
    connect(p, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) finish({}, false); });
    QTimer::singleShot(5000, p, [guard] { if (guard && guard->state() != QProcess::NotRunning) { guard->setProperty("timedOut", true); guard->kill(); } });
    p->start(exe, {QStringLiteral("-q"), QStringLiteral("-d"), QStringLiteral("ECC,ROW_REMAPPER,PAGE_RETIREMENT")});
}

void AdvancedHealthPage::refreshIncidents() {
    ++incidentReportGeneration_;
    // The saved health.log (up to 8 MiB) and the note store are read on a worker; only the newest
    // request fills the list.
    const quint64 mine = ++incidentGeneration_;
    QPointer<AdvancedHealthPage> self(this);
    QThreadPool::globalInstance()->start([self, mine] {
        const QJsonObject notes = advanceddiagnostics::incidentNotes();
        QList<diagsrc::LogLine> events = diagsrc::savedEvents();
        // A note outlives its log line: those incidents are listed from the note store, in time order.
        const QList<diagsrc::LogLine> lost = advanceddiagnostics::lostIncidentEvents(events, notes);
        if (!lost.isEmpty()) {
            events = lost + events;
            std::stable_sort(events.begin(), events.end(),
                             [](const diagsrc::LogLine &x, const diagsrc::LogLine &y) { return x.time < y.time; });
        }
        auto list = advanceddiagnostics::incidents(events, notes);
        const int stored = advanceddiagnostics::incidentNoteCount();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, mine, list = std::move(list), stored] {
            if (self && self->incidentGeneration_ == mine) self->populateIncidents(list, stored);
        }, Qt::QueuedConnection);
    });
}

void AdvancedHealthPage::populateIncidents(const QList<advanceddiagnostics::Incident> &list, int storedNotes) {
    const QString keep = incidents_->currentItem() ? incidents_->currentItem()->data(0, Qt::UserRole).toString() : QString();
    const bool openOnly = incidentFilter_->currentData().toString() == QStringLiteral("open");
    const int scroll = incidents_->verticalScrollBar()->value();
    stashIncidentDraft();
    loadedIncident_.clear();
    const QSignalBlocker blocker(incidents_);
    incidents_->clear();
    QTreeWidgetItem *select = nullptr;
    for (const advanceddiagnostics::Incident &i : list) {
        if (openOnly && i.status == QStringLiteral("Resolved")) continue;
        auto *it = new QTreeWidgetItem({i.line.time, i.line.kind.toUpper(), i.line.title, statusLabel(i.status),
                                        i.reviewed ? tr("Yes") : QString(), i.family.section(QLatin1Char(':'), 1)});
        it->setData(0, Qt::UserRole, i.line.key());
        it->setData(3, Qt::UserRole + 1, i.status);
        // Keep the displayed event's bounded evidence with its note in one atomic write.
        if (i.line.kind != QStringLiteral("note")) {
            QJsonObject event{{"time", i.line.time}, {"level", i.line.level}, {"kind", i.line.kind},
                              {"title", i.line.title.left(200)}, {"text", i.line.text.left(300)}};
            if (!i.line.fields.isEmpty()) event.insert(QStringLiteral("fields"), i.line.fields);
            it->setData(0, Qt::UserRole + 1, event);
        }
        it->setData(3, Qt::UserRole, i.reopenedFrom);
        it->setData(4, Qt::UserRole, i.previousNote);
        it->setData(5, Qt::UserRole, i.family);
        if (!i.reopenedFrom.isEmpty())
            it->setToolTip(3, tr("This error family on the same device was marked resolved before and happened again."));
        it->setData(1, Qt::UserRole, i.line.text);
        it->setData(2, Qt::UserRole, i.line.fields);  // format 2: code, pci, ts_us …
        it->setToolTip(2, i.line.text);
        glyphs::cell(it, 1, glyphs::eventKind(i.line.kind));
        if (i.line.level == QStringLiteral("critical")) it->setForeground(1, QColor(theme::DANGER));
        incidents_->addTopLevelItem(it);
        if (i.line.key() == keep) select = it;
    }
    for (int c = 0; c < 6; ++c) if (c != 2) incidents_->resizeColumnToContents(c);
    updateStoreInfo(storedNotes);
    message_->setText(list.isEmpty() ? tr("No classified event is saved yet (Health → Events & alerts records them while Centurion runs).")
                                     : tr("%1 saved event(s), newest first.").arg(list.size()));
    if (select) incidents_->setCurrentItem(select);
    else if (incidents_->topLevelItemCount()) incidents_->setCurrentItem(incidents_->topLevelItem(0));
    filterIncidents();
    selectIncident();
    incidents_->verticalScrollBar()->setValue(scroll);
}

void AdvancedHealthPage::stashIncidentDraft() {
    if (loadedIncident_.isEmpty()) return;
    const IncidentDraft draft{note_->toPlainText(), incidentStatus_->currentData().toString()};
    if (draft.note != originalIncident_.note || draft.status != originalIncident_.status)
        drafts_.insert(loadedIncident_, draft);
    else drafts_.remove(loadedIncident_);
}

void AdvancedHealthPage::updateDraftInfo() {
    const bool editing = !loadedIncident_.isEmpty();
    const bool dirty = editing && (note_->toPlainText() != originalIncident_.note
                        || incidentStatus_->currentData().toString() != originalIncident_.status);
    const int length = int(note_->toPlainText().size());
    draftInfo_->setText(editing ? tr("%1 / 2000 characters%2").arg(length)
        .arg(dirty ? tr(" · Unsaved draft (kept in this window until saved or closed)") : QString()) : QString());
    save_->setEnabled(editing && length <= 2000);
}

void AdvancedHealthPage::filterIncidents() {
    const QString needle = incidentSearch_->text().trimmed();
    int visible = 0, scoped = 0;
    QTreeWidgetItem *first = nullptr;
    for (int i = 0; i < incidents_->topLevelItemCount(); ++i) {
        auto *it = incidents_->topLevelItem(i);
        bool match = needle.isEmpty() || it->data(1, Qt::UserRole).toString().contains(needle, Qt::CaseInsensitive);
        for (int c = 0; c < it->columnCount() && !match; ++c) match = it->text(c).contains(needle, Qt::CaseInsensitive);
        const bool inScope = incidentFilter_->currentData().toString() != QStringLiteral("open") ||
            it->data(3, Qt::UserRole + 1).toString() != QStringLiteral("Resolved");
        if (inScope) ++scoped;
        match &= inScope;
        it->setHidden(!match);
        if (match) { ++visible; if (!first) first = it; }
    }
    incidentCount_->setText(tr("Showing %1 / %2 incidents in this scope").arg(visible).arg(scoped));
    if (!incidents_->currentItem() || incidents_->currentItem()->isHidden()) incidents_->setCurrentItem(first);
}

void AdvancedHealthPage::selectIncident() {
    ++incidentReportGeneration_;
    stashIncidentDraft();
    loadedIncident_.clear();
    QTreeWidgetItem *it = incidents_->currentItem();
    const bool hasEvidence = it && !it->isHidden() && !it->data(0, Qt::UserRole + 1).toJsonObject().isEmpty();
    incidentReportButton_->setEnabled(!busy_ && hasEvidence);
    const QSignalBlocker b1(note_), b2(incidentStatus_);
    if (!it || it->isHidden()) {
        incidentInfo_->setPlainText(tr("Select an event.")); note_->clear();
        note_->setEnabled(false); incidentStatus_->setEnabled(false); updateDraftInfo(); return;
    }
    note_->setEnabled(true);
    incidentStatus_->setEnabled(true);
    const QString key = it->data(0, Qt::UserRole).toString();
    const QString title = it->text(2), text = it->data(1, Qt::UserRole).toString();
    // Format-2 lines keep the event's code; older lines only have it in the title.
    QJsonObject ev = it->data(2, Qt::UserRole).toJsonObject();
    if (!ev.contains(QStringLiteral("code")))
        ev.insert(QStringLiteral("code"), QRegularExpression(QStringLiteral(R"(Xid (\d+))")).match(title).captured(1).toInt());
    ev.insert(QStringLiteral("kind"), it->text(1).toLower());
    ev.insert(QStringLiteral("title"), title);
    ev.insert(QStringLiteral("text"), text);
    QString html = eventinfo::html(ev, title);
    if (const QString from = it->data(3, Qt::UserRole).toString(); !from.isEmpty()) {
        const QString previous = it->data(4, Qt::UserRole).toString();
        html.prepend(QStringLiteral("<p style='color:%1'><b>%2</b><br>%3</p>").arg(QString::fromLatin1(theme::WARN),
            tr("Reopened: the same error family on the same device was resolved before (%1).").arg(from.toHtmlEscaped()),
            previous.isEmpty() ? tr("The earlier incident has no note.") : tr("Earlier note: %1").arg(previous.toHtmlEscaped())));
    }
    incidentInfo_->setHtml(html);
    // The saved status and note of this incident: an unchanged Save must never erase them.
    const QJsonObject saved = advanceddiagnostics::incidentNote(key);
    originalIncident_ = {saved.value(QStringLiteral("note")).toString(), saved.value(QStringLiteral("status")).toString(QStringLiteral("New"))};
    const IncidentDraft draft = drafts_.value(key, originalIncident_);
    loadedIncident_ = key;
    note_->setPlainText(draft.note);
    const int at = incidentStatus_->findData(draft.status);
    incidentStatus_->setCurrentIndex(at >= 0 ? at : 0);
    updateDraftInfo();
}

void AdvancedHealthPage::updateStoreInfo(int used) {
    if (used < 0) used = advanceddiagnostics::incidentNoteCount();
    const int limit = advanceddiagnostics::IncidentNoteLimit;
    storeInfo_->setText(tr("Notes: %1 / %2").arg(used).arg(limit));
    theme::setLiveSheet(storeInfo_, [full = used * 10 >= limit * 9] { return full ? QStringLiteral("color:%1").arg(theme::WARN) : QString(); });
    storeInfo_->setToolTip(used >= limit ? tr("The note store is full: delete notes or archive resolved ones to add new notes.")
                                         : tr("Incident notes are kept privately; resolved ones can be archived."));
}

void AdvancedHealthPage::markReviewed(bool family) {
    QStringList keys;
    if (family) {
        QTreeWidgetItem *cur = incidents_->currentItem();
        if (!cur) return;
        const QString fam = cur->data(5, Qt::UserRole).toString();
        for (int i = 0; i < incidents_->topLevelItemCount(); ++i)
            if (incidents_->topLevelItem(i)->data(5, Qt::UserRole).toString() == fam)
                keys << incidents_->topLevelItem(i)->data(0, Qt::UserRole).toString();
    } else {
        for (QTreeWidgetItem *it : incidents_->selectedItems()) keys << it->data(0, Qt::UserRole).toString();
    }
    if (keys.isEmpty()) return;
    QHash<QString, QJsonObject> events;
    for (int i = 0; i < incidents_->topLevelItemCount(); ++i) {
        const auto *row = incidents_->topLevelItem(i);
        const auto key = row->data(0, Qt::UserRole).toString();
        if (keys.contains(key)) events.insert(key, row->data(0, Qt::UserRole + 1).toJsonObject());
    }
    const QString err = advanceddiagnostics::setIncidentsReviewed(keys, true, events);
    message_->setText(err.isEmpty() ? tr("%n incident(s) marked reviewed.", nullptr, int(keys.size())) : tr("Not marked: %1").arg(err));
    if (err.isEmpty()) {
        refreshIncidents();
    }
}

void AdvancedHealthPage::saveNote() {
    QTreeWidgetItem *it = incidents_->currentItem();
    if (!it || it->isHidden() || loadedIncident_ != it->data(0, Qt::UserRole).toString() || note_->toPlainText().size() > 2000) return;
    const QString status = incidentStatus_->currentData().toString();
    // Feature 6: the configuration a fix was made under, so Fix verification can tell whether it still applies.
    const QJsonObject stamp = status == QStringLiteral("Monitoring") || status == QStringLiteral("Resolved") ? healthcenter::verificationStamp() : QJsonObject{};
    const QString err = advanceddiagnostics::saveIncident(it->data(0, Qt::UserRole).toString(), status, note_->toPlainText(), stamp, it->data(0, Qt::UserRole + 1).toJsonObject());
    message_->setText(err.isEmpty() ? tr("Note saved.") : tr("Not saved: %1").arg(err));
    if (err.isEmpty()) {
        it->setText(3, incidentStatus_->currentText());
        it->setData(3, Qt::UserRole + 1, status);
        updateStoreInfo();
        originalIncident_ = {note_->toPlainText(), incidentStatus_->currentData().toString()};
        drafts_.remove(loadedIncident_);
        updateDraftInfo();
        filterIncidents();
    }
}

void AdvancedHealthPage::hcAction() {
    const QString code = feature_->currentData().toString();
    if (code == QStringLiteral("HC47")) {
        const QString err = healthcenter::markChecked();
        message_->setText(err.isEmpty() ? tr("Marked as checked. Later changes are listed here.") : tr("Not saved: %1").arg(err));
        if (err.isEmpty()) run();
        return;
    }
    if (code != QStringLiteral("HC45")) return;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Add maintenance"));
    auto *form = new QFormLayout(&dialog);
    auto *kind = new QComboBox;
    const QStringList labels = {tr("Fan cleaning"), tr("Thermal paste"), tr("Battery replacement"), tr("SSD replacement"), tr("Other")};
    const QStringList kinds = healthcenter::maintenanceKinds();
    for (int i = 0; i < kinds.size() && i < labels.size(); ++i) kind->addItem(labels.at(i), kinds.at(i));
    auto *date = new QDateEdit(QDate::currentDate());
    date->setCalendarPopup(true);
    date->setMaximumDate(QDate::currentDate());
    date->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    auto *note = new QLineEdit;
    note->setMaxLength(500);
    note->setPlaceholderText(tr("Optional: what was done"));
    form->addRow(tr("Work:"), kind);
    form->addRow(tr("Date:"), date);
    form->addRow(tr("Note:"), note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    const QString err = healthcenter::addMaintenance(kind->currentData().toString(), date->date().toString(Qt::ISODate), note->text());
    message_->setText(err.isEmpty() ? tr("Maintenance recorded.") : tr("Not saved: %1").arg(err));
    if (err.isEmpty()) run();
}

void AdvancedHealthPage::refreshPresets() {
    populateChecks(feature_->currentData().toString());
}

void AdvancedHealthPage::newPreset() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Save preset"));
    auto *v = new QVBoxLayout(&dialog);
    auto *name = new QLineEdit;
    name->setMaxLength(60);
    name->setPlaceholderText(tr("Preset name"));
    v->addWidget(name);
    v->addWidget(new QLabel(tr("Read-only checks to run together (at most 12):")));
    auto *list = new QListWidget;
    const QString current = presetSeed_;
    for (const QString &c : healthcenter::presetCandidates()) {
        auto *item = new QListWidgetItem(QStringLiteral("%1 · %2").arg(c, checkLabel(c)), list);
        item->setData(Qt::UserRole, c);
        item->setCheckState(c == current ? Qt::Checked : Qt::Unchecked);
    }
    v->addWidget(list, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    v->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.resize(520, 560);
    if (dialog.exec() != QDialog::Accepted) return;
    healthcenter::Preset p{name->text(), {}};
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->checkState() == Qt::Checked) p.codes << list->item(i)->data(Qt::UserRole).toString();
    const QString err = healthcenter::savePreset(p);
    if (!err.isEmpty()) { message_->setText(tr("Not saved: %1").arg(err)); return; }
    populateChecks(QStringLiteral("PRESET:") + p.name.simplified());
    message_->setText(tr("Preset saved."));
}

void AdvancedHealthPage::openIncidentReport() {
    QTreeWidgetItem *it = incidents_->currentItem();
    if (!it || it->isHidden() || busy_ || it->data(0, Qt::UserRole + 1).toJsonObject().isEmpty()) return;
    const QString key = it->data(0, Qt::UserRole).toString();
    const auto generation = ++incidentReportGeneration_;
    ++incidentGeneration_;
    setBusy(true);
    incidentReportButton_->setEnabled(false);
    message_->setText(tr("Collecting the incident's records…"));
    const QJsonObject monitor = monitorstatus::toJson();
    QPointer<AdvancedHealthPage> self(this);
    QThreadPool::globalInstance()->start([self, key, monitor, generation] {
        const healthcenter::Sources src = healthcenter::sourcesFromSystem(QStringLiteral("HC46"), {{QStringLiteral("monitor"), monitor}});
        diag::Report report;
        bool found = false;
        for (const diagsrc::LogLine &l : src.events)
            if (l.key() == key) { report = healthcenter::incidentExport(l, src); found = true; }
        if (!found) {
            for (const auto &line : advanceddiagnostics::lostIncidentEvents(src.events, src.notes)) {
                if (line.key() != key || line.kind == QStringLiteral("note")) continue;
                report = healthcenter::incidentExport(line, src);
                report.limits << tr("Only the retained incident summary is available; the original event is outside the saved log scan.");
                found = true;
                break;
            }
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, report, found, key, generation] {
            if (!self) return;
            self->setBusy(false);
            const auto *current = self->incidents_->currentItem();
            self->incidentReportButton_->setEnabled(current && !current->isHidden() &&
                !current->data(0, Qt::UserRole + 1).toJsonObject().isEmpty());
            if (self->incidentReportGeneration_ != generation || self->feature_->currentData().toString() != QStringLiteral("H17") ||
                !current || current->isHidden() || current->data(0, Qt::UserRole).toString() != key) {
                self->message_->setText(tr("Incident selection changed; run the report again."));
                return;
            }
            if (!found) { self->message_->setText(tr("The incident is outside the saved log scan and has no retained summary.")); return; }
            self->stashIncidentDraft();
            self->incidentReport_ = true;
            self->view_->setReport(report);
            self->stack_->setCurrentWidget(self->view_);
            self->scan_->setText(tr("Back to incidents"));
            self->message_->clear();
        }, Qt::QueuedConnection);
    });
}
