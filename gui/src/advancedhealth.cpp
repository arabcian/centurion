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
#include "privileged.h"
#include "ryzentab.h"
#include "systemdiagnostics.h"
#include "theme.h"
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
#include <QScrollBar>
#include <QStandardItemModel>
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
    auto *help = new QLabel(tr("Investigations read what Centurion already records (boot history, saved kernel logs, sleep log, CO Search records) and "
                               "say what it means. Nothing runs until you press Run; no hardware setting is changed."));
    help->setWordWrap(true);
    help->setProperty("role", "muted");
    v->addWidget(help);
    auto *top = new QHBoxLayout;
    feature_ = new QComboBox;
    for (const auto &[code, name] : features()) {
        if (QLatin1String(code) == QLatin1String("H06")) {  // the everyday checks above, the rest under one heading
            feature_->addItem(QStringLiteral("── ") + tr("More checks") + QStringLiteral(" ──"), QString());
            if (auto *model = qobject_cast<QStandardItemModel *>(feature_->model()))
                model->item(feature_->count() - 1)->setEnabled(false);
        }
        feature_->addItem(tr(name), QString::fromLatin1(code));
    }
    // Health Center checks, grouped as the Health Center layout groups them; saved presets last.
    const auto heading = [this](const QString &text) {
        feature_->addItem(QStringLiteral("── ") + text + QStringLiteral(" ──"), QString());
        if (auto *model = qobject_cast<QStandardItemModel *>(feature_->model())) model->item(feature_->count() - 1)->setEnabled(false);
    };
    using HS = healthcenter::Section;
    for (HS section : {HS::Incidents, HS::Diagnostics, HS::HardwareHealth, HS::PowerSleep, HS::History, HS::Maintenance}) {
        heading(healthcenter::sectionName(section));
        for (const healthcenter::Feature &f : healthcenter::features())
            if (f.section == section) feature_->addItem(QCoreApplication::translate("healthcenter", f.name), QString::fromLatin1(f.code));
    }
    presetStart_ = feature_->count();
    top->addWidget(feature_, 1);
    category_ = new QComboBox;
    for (const advanceddiagnostics::TriageCategory &c : advanceddiagnostics::triageCategories())
        category_->addItem(QCoreApplication::translate("advanceddiagnostics", c.label), c.key);
    category_->setToolTip(tr("Investigation category (use System Overview to start guided triage)."));
    top->addWidget(category_, 1);
    scan_ = new QPushButton(tr("Run"));
    top->addWidget(scan_);
    gpuQuery_ = new QPushButton(tr("Query ECC (wakes the GPU)"));
    gpuQuery_->setToolTip(tr("Runs nvidia-smi -q -d ECC,ROW_REMAPPER,PAGE_RETIREMENT. A sleeping dGPU is woken for it."));
    top->addWidget(gpuQuery_);
    hcAction_ = new QPushButton;
    top->addWidget(hcAction_);
    newPreset_ = new QPushButton(tr("Save preset…"));
    newPreset_->setToolTip(tr("Saves a set of read-only checks that run together with one click."));
    top->addWidget(newPreset_);
    deletePreset_ = new QPushButton(tr("Delete preset"));
    top->addWidget(deletePreset_);
    v->addLayout(top);
    message_ = new QLabel;
    message_->setWordWrap(true);
    message_->setProperty("role", "muted");
    v->addWidget(message_);
    // After a triage: the pages and tools that fit the category, one click away.
    related_ = new QWidget;
    related_->setLayout(new QGridLayout);
    related_->layout()->setContentsMargins(0, 0, 0, 0);
    related_->setVisible(false);
    v->addWidget(related_);

    stack_ = new QStackedWidget;
    view_ = new DiagReportView;
    view_->setCompact(true);  // snapshot, history and evidence tools behind one "More…" menu
    connect(view_, &DiagReportView::showBoots, this, &AdvancedHealthPage::showBoots);
    stack_->addWidget(view_);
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
    incidentReportButton_->setToolTip(tr("The incident with its explanation, kernel lines, sensor history, configuration, note and related findings, "
                                         "as a report you can copy or save (with a preview that masks private details)."));
    saveRow->addWidget(incidentReportButton_);
    saveRow->addStretch(1);
    save_ = new QPushButton(tr("Save note"));
    saveRow->addWidget(save_);
    rv->addLayout(saveRow);
    // Review marks (feature 48), and room in the note store (B7).
    auto *reviewRow = new QHBoxLayout;
    markReviewed_ = new QPushButton(tr("Mark selected reviewed"));
    markReviewed_->setToolTip(tr("Marks the selected incidents reviewed. Their status, note and severity stay as they are."));
    markFamily_ = new QPushButton(tr("Mark family reviewed"));
    markFamily_->setToolTip(tr("Marks every listed incident of the selected incident's error family reviewed."));
    reviewRow->addWidget(markReviewed_, 1);
    reviewRow->addWidget(markFamily_, 1);
    rv->addLayout(reviewRow);
    auto *storeRow = new QHBoxLayout;
    storeInfo_ = new QLabel;
    storeInfo_->setProperty("role", "muted");
    storeRow->addWidget(storeInfo_, 1);
    deleteNote_ = new QPushButton(tr("Delete note"));
    archiveResolved_ = new QPushButton(tr("Archive resolved"));
    archiveResolved_->setToolTip(tr("Moves the notes of resolved incidents to a separate archive file, freeing room in the note store."));
    storeRow->addWidget(deleteNote_);
    storeRow->addWidget(archiveResolved_);
    rv->addLayout(storeRow);
    split->addWidget(right);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    workspace::rememberSplitter(split, workspace::key(theme::experimentalEnabled(),
                                                       QStringLiteral("health/incidents/splitter")));
    ih->addWidget(split, 1);
    stack_->addWidget(incidentPage_);
    v->addWidget(stack_, 1);

    connect(feature_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { updateMode(); });
    connect(scan_, &QPushButton::clicked, this, [this] { run(); });
    connect(gpuQuery_, &QPushButton::clicked, this, [this] { activeGpuQuery(); });
    connect(incidents_, &QTreeWidget::currentItemChanged, this, [this] { selectIncident(); });
    connect(incidentFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { refreshIncidents(); });
    connect(save_, &QPushButton::clicked, this, [this] { saveNote(); });
    connect(markReviewed_, &QPushButton::clicked, this, [this] { markReviewed(false); });
    connect(markFamily_, &QPushButton::clicked, this, [this] { markReviewed(true); });
    connect(deleteNote_, &QPushButton::clicked, this, [this] {
        QTreeWidgetItem *it = incidents_->currentItem();
        if (!it) return;
        const QString key = it->data(0, Qt::UserRole).toString();
        const QString err = advanceddiagnostics::deleteIncidentNote(key);
        message_->setText(err.isEmpty() ? tr("Note deleted.") : tr("Not deleted: %1").arg(err));
        if (err.isEmpty()) { drafts_.remove(key); refreshIncidents(); }
    });
    connect(archiveResolved_, &QPushButton::clicked, this, [this] {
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
        message_->setText(err.isEmpty() ? tr("Preset deleted.") : tr("Not deleted: %1").arg(err));
        if (err.isEmpty()) refreshPresets();
    });
    connect(incidentReportButton_, &QPushButton::clicked, this, &AdvancedHealthPage::openIncidentReport);
    connect(incidentSearch_, &QLineEdit::textChanged, this, &AdvancedHealthPage::filterIncidents);
    connect(note_, &QPlainTextEdit::textChanged, this, &AdvancedHealthPage::updateDraftInfo);
    connect(incidentStatus_, &QComboBox::currentIndexChanged, this, &AdvancedHealthPage::updateDraftInfo);
    refreshPresets();
    updateMode();
}

void AdvancedHealthPage::updateMode() {
    const QString code = feature_->currentData().toString();
    const bool incidents = code == QStringLiteral("H17");
    incidentReport_ = false;
    stack_->setCurrentWidget(incidents ? incidentPage_ : static_cast<QWidget *>(view_));
    hcAction_->setVisible(code == QStringLiteral("HC45") || code == QStringLiteral("HC47"));
    hcAction_->setText(code == QStringLiteral("HC45") ? tr("Add maintenance…") : tr("Mark as checked"));
    hcAction_->setToolTip(code == QStringLiteral("HC45") ? tr("Records a fan cleaning, new thermal paste or a replaced part with its date.")
                                                         : tr("Keeps the current BIOS, kernel, drivers and settings; later changes are listed here."));
    deletePreset_->setVisible(code.startsWith(QStringLiteral("PRESET:")));
    category_->setVisible(code == QStringLiteral("H18"));
    gpuQuery_->setVisible(code == QStringLiteral("H16"));
    gpuQuery_->setEnabled(false);  // after the passive part has run
    related_->setVisible(false);
    scan_->setText(incidents ? tr("Reload") : tr("Run"));
    message_->clear();
    if (incidents) refreshIncidents();
    else view_->setMessage(code == QStringLiteral("H18") ? tr("Use System Overview to start guided triage, or rerun the selected category.") : tr("Press Run to read the sources of this investigation."));
}

void AdvancedHealthPage::run() {
    if (busy_) return;
    const QString code = feature_->currentData().toString();
    if (code == QStringLiteral("H17")) {
        if (incidentReport_) {  // back from an incident's full report
            incidentReport_ = false;
            stack_->setCurrentWidget(incidentPage_);
            scan_->setText(tr("Reload"));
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
        if (codes.isEmpty()) { message_->setText(tr("This preset no longer exists.")); refreshPresets(); return; }
    }
    QStringList ops;
    for (const QString &c : codes) for (const QString &op : investigations::opsFor(c)) if (!ops.contains(op)) ops << op;
    busy_ = true;
    scan_->setEnabled(false);
    feature_->setEnabled(false);  // a late reply must not land under another investigation
    category_->setEnabled(false);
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
                for (const QString &c : codes)
                    reports << (c == QStringLiteral("S18") ? systemdiagnostics::kernelDeps(systemdiagnostics::kernelConfig(), diagsrc::savedKernel())
                                                           : investigations::reportFor(c, data));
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
    busy_ = false;
    scan_->setEnabled(true);
    feature_->setEnabled(true);
    category_->setEnabled(true);
    lastEvidence_ = data.value(QStringLiteral("diagnostics"));
    view_->setReport(report);
    if (code == QStringLiteral("H18")) showRelated(toolcatalog::relatedFor(category));
    // H01 counts faults per boot: the boots and their fault kinds are on Boot History.
    else if (code == QStringLiteral("H01")) showRelated({"page:boot", "page:monitor", "page:curves"});
    gpuQuery_->setEnabled(code == QStringLiteral("H16"));
    message_->setText(failed.isEmpty() ? QString() : tr("Not available: %1. The report says Unknown where that data was needed.").arg(failed.join(QStringLiteral("; "))));
}

void AdvancedHealthPage::startTriage(const QString &category) {
    if (busy_) return;
    const int f = feature_->findData(QStringLiteral("H18"));
    const int c = category_->findData(category);
    if (f < 0 || c < 0) return;
    feature_->setCurrentIndex(f);
    category_->setCurrentIndex(c);
    run();
}

void AdvancedHealthPage::showRelated(const QStringList &targets) {
    auto *row = static_cast<QGridLayout *>(related_->layout());
    while (QLayoutItem *item = row->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    auto *title = new QLabel(tr("Look next:"));
    title->setProperty("role", "muted");
    row->addWidget(title, 0, 0, 1, 3);
    int links = 0;
    for (const QString &target : targets) {
        const QString name = targetLabel_ ? targetLabel_(target) : QString();
        if (name.isEmpty()) continue;  // not on this system (no dGPU, no battery …)
        auto *b = new QPushButton(name);
        b->setToolTip(target.startsWith(QLatin1String("tool:")) ? tr("Opens this System tool; it reads its sources when it opens.")
                                                                : tr("Opens this Health page."));
        connect(b, &QPushButton::clicked, this, [this, target] { Q_EMIT openTarget(target); });
        row->addWidget(b, 1 + links / 3, links % 3);  // three a row: a narrow window does not grow
        ++links;
    }
    related_->setVisible(links > 0);
}

void AdvancedHealthPage::activeGpuQuery() {
    if (feature_->currentData().toString() != QStringLiteral("H16") || busy_) return;
    QString exe = QStandardPaths::findExecutable(QStringLiteral("nvidia-smi"));
    if (exe.isEmpty()) exe = QStandardPaths::findExecutable(QStringLiteral("nvidia-smi"), {QStringLiteral("/opt/bin"), QStringLiteral("/usr/bin")});
    if (exe.isEmpty()) { message_->setText(tr("nvidia-smi is not installed.")); return; }
    busy_ = true;
    gpuQuery_->setEnabled(false);
    scan_->setEnabled(false);
    message_->setText(tr("Asking the driver (this wakes the GPU)…"));
    auto *p = new QProcess(this);
    consolelog::watch(p);
    p->setProcessChannelMode(QProcess::MergedChannels);
    QPointer<QProcess> guard(p);
    auto finish = [this, p](const QString &out, bool ok) {
        busy_ = false;
        scan_->setEnabled(true);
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
    // The saved health.log (up to 8 MiB) and the note store are read on a worker; only the newest
    // request fills the list.
    const quint64 mine = ++incidentGeneration_;
    QPointer<AdvancedHealthPage> self(this);
    QThreadPool::globalInstance()->start([self, mine] {
        auto list = advanceddiagnostics::incidents(diagsrc::savedEvents(), advanceddiagnostics::incidentNotes());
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
        it->setData(3, Qt::UserRole, i.reopenedFrom);
        it->setData(4, Qt::UserRole, i.previousNote);
        it->setData(5, Qt::UserRole, i.family);
        if (!i.reopenedFrom.isEmpty())
            it->setToolTip(3, tr("This error family on the same device was marked resolved before and happened again."));
        it->setData(1, Qt::UserRole, i.line.text);
        it->setData(2, Qt::UserRole, i.line.fields);  // format 2: code, pci, ts_us …
        it->setToolTip(2, i.line.text);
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
    int visible = 0;
    QTreeWidgetItem *first = nullptr;
    for (int i = 0; i < incidents_->topLevelItemCount(); ++i) {
        auto *it = incidents_->topLevelItem(i);
        bool match = needle.isEmpty() || it->data(1, Qt::UserRole).toString().contains(needle, Qt::CaseInsensitive);
        for (int c = 0; c < it->columnCount() && !match; ++c) match = it->text(c).contains(needle, Qt::CaseInsensitive);
        it->setHidden(!match);
        if (match) { ++visible; if (!first) first = it; }
    }
    incidentCount_->setText(tr("Showing %1 / %2 incidents in this scope").arg(visible).arg(incidents_->topLevelItemCount()));
    if (!incidents_->currentItem() || incidents_->currentItem()->isHidden()) incidents_->setCurrentItem(first);
}

void AdvancedHealthPage::selectIncident() {
    stashIncidentDraft();
    loadedIncident_.clear();
    QTreeWidgetItem *it = incidents_->currentItem();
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
    const QString err = advanceddiagnostics::setIncidentsReviewed(keys, true);
    message_->setText(err.isEmpty() ? tr("%n incident(s) marked reviewed.", nullptr, int(keys.size())) : tr("Not marked: %1").arg(err));
    if (err.isEmpty()) refreshIncidents();
}

void AdvancedHealthPage::saveNote() {
    QTreeWidgetItem *it = incidents_->currentItem();
    if (!it || it->isHidden() || loadedIncident_ != it->data(0, Qt::UserRole).toString() || note_->toPlainText().size() > 2000) return;
    const QString status = incidentStatus_->currentData().toString();
    // Feature 6: the configuration a fix was made under, so Fix verification can tell whether it still applies.
    const QJsonObject stamp = status == QStringLiteral("Monitoring") || status == QStringLiteral("Resolved") ? healthcenter::verificationStamp() : QJsonObject{};
    const QString err = advanceddiagnostics::saveIncident(it->data(0, Qt::UserRole).toString(), status, note_->toPlainText(), stamp);
    message_->setText(err.isEmpty() ? tr("Note saved.") : tr("Not saved: %1").arg(err));
    if (err.isEmpty()) {
        it->setText(3, incidentStatus_->currentText());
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
    if (presetStart_ < 0) return;
    const QString keep = feature_->currentData().toString();
    const QSignalBlocker blocker(feature_);
    while (feature_->count() > presetStart_) feature_->removeItem(feature_->count() - 1);
    const QList<healthcenter::Preset> list = healthcenter::presets();
    if (!list.isEmpty()) {
        feature_->addItem(QStringLiteral("── ") + tr("Presets") + QStringLiteral(" ──"), QString());
        if (auto *model = qobject_cast<QStandardItemModel *>(feature_->model())) model->item(feature_->count() - 1)->setEnabled(false);
        for (const healthcenter::Preset &p : list) feature_->addItem(p.name, QStringLiteral("PRESET:") + p.name);
    }
    const int at = feature_->findData(keep);
    feature_->setCurrentIndex(at >= 0 ? at : 0);
    if (at < 0) updateMode();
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
    const QString current = feature_->currentData().toString();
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
    message_->setText(err.isEmpty() ? tr("Preset saved.") : tr("Not saved: %1").arg(err));
    if (!err.isEmpty()) return;
    refreshPresets();
    const int at = feature_->findData(QStringLiteral("PRESET:") + p.name.simplified());
    if (at >= 0) feature_->setCurrentIndex(at);
}

void AdvancedHealthPage::openIncidentReport() {
    QTreeWidgetItem *it = incidents_->currentItem();
    if (!it || it->isHidden() || busy_) return;
    const QString key = it->data(0, Qt::UserRole).toString();
    busy_ = true;
    incidentReportButton_->setEnabled(false);
    message_->setText(tr("Collecting the incident's records…"));
    const QJsonObject monitor = monitorstatus::toJson();
    QPointer<AdvancedHealthPage> self(this);
    QThreadPool::globalInstance()->start([self, key, monitor] {
        const healthcenter::Sources src = healthcenter::sourcesFromSystem(QStringLiteral("HC46"), {{QStringLiteral("monitor"), monitor}});
        diag::Report report;
        bool found = false;
        for (const diagsrc::LogLine &l : src.events)
            if (l.key() == key) { report = healthcenter::incidentExport(l, src); found = true; }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, report, found] {
            if (!self) return;
            self->busy_ = false;
            self->incidentReportButton_->setEnabled(true);
            if (!found) { self->message_->setText(tr("The incident is no longer in the saved log.")); return; }
            self->stashIncidentDraft();
            self->incidentReport_ = true;
            self->view_->setReport(report);
            self->stack_->setCurrentWidget(self->view_);
            self->scan_->setText(tr("Back to incidents"));
            self->message_->clear();
        }, Qt::QueuedConnection);
    });
}
