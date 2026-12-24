#include "healthevidence.h"
#include "glyphs.h"

#include "advancedhealth.h"
#include "diagreportview.h"
#include "diagsources.h"
#include "evidencereports.h"
#include "incidentfocus.h"
#include "privileged.h"
#include "theme.h"
#include "healthboard.h"

#include <QCoreApplication>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QSettings>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QSignalBlocker>
#include <QTimer>
#include <QScrollArea>
#include <QVBoxLayout>

static const QString FOCUS_KEY = QStringLiteral("health/evidenceFocus");
static QSettings guiIni() { return QSettings(QSettings::IniFormat, QSettings::UserScope, QStringLiteral("centurion"), QStringLiteral("gui")); }
static QString samplePath() { return diagsrc::dataDir() + QStringLiteral("/aer-last-sample.json"); }

// Reports, one per component, in the order a reader looks for a fault: CPU and memory, buses and disks,
// GPUs, then the devices around them. Each is one report (investigations::reportFor) over the same scan.
struct Component { const char *code, *name; };
static const Component COMPONENTS[] = {
    {"H02", QT_TRANSLATE_NOOP("HealthEvidencePage", "Machine Checks")},
    {"H19", QT_TRANSLATE_NOOP("HealthEvidencePage", "Kernel")},
    {"H23", QT_TRANSLATE_NOOP("HealthEvidencePage", "Memory")},
    {"H03", QT_TRANSLATE_NOOP("HealthEvidencePage", "PCIe Errors")},
    {"H20", QT_TRANSLATE_NOOP("HealthEvidencePage", "Storage")},
    {"H05", QT_TRANSLATE_NOOP("HealthEvidencePage", "File Systems")},
    {"H04", QT_TRANSLATE_NOOP("HealthEvidencePage", "NVIDIA Xid")},
    {"H21", QT_TRANSLATE_NOOP("HealthEvidencePage", "AMD / Intel GPU")},
    {"H22", QT_TRANSLATE_NOOP("HealthEvidencePage", "Thermal & Power")},
    {"H24", QT_TRANSLATE_NOOP("HealthEvidencePage", "USB")},
    {"H25", QT_TRANSLATE_NOOP("HealthEvidencePage", "Audio")},
    {"H09", QT_TRANSLATE_NOOP("HealthEvidencePage", "Wi-Fi / Bluetooth")},
    {"H26", QT_TRANSLATE_NOOP("HealthEvidencePage", "Firmware & Drivers")}};

HealthEvidencePage::HealthEvidencePage(QWidget *parent) : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    const bool experimental = theme::experimentalEnabled();
    if (experimental) {
        layout->setContentsMargins(theme::GAP_S, theme::GAP_XS, theme::GAP_S, theme::GAP_XS);
        layout->setSpacing(theme::GAP_XS);
    } else {
        layout->setContentsMargins(8, 7, 8, 7);
    }
    auto *row = new QHBoxLayout;
    auto *filterRow = new QHBoxLayout;
    scan_ = new QPushButton(tr("Scan this boot"));
    glyphs::button(scan_, "lens");
    if (!experimental) row->addWidget(scan_);
    component_ = new QComboBox;
    component_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    component_->setMinimumContentsLength(12);
    component_->setObjectName(QStringLiteral("healthComponent"));
    component_->setAccessibleName(tr("Component report"));
    row->addWidget(component_, 1);
    nextFinding_ = new QPushButton(tr("Next finding"));
    glyphs::button(nextFinding_, "notice");
    nextFinding_->hide();
    row->addWidget(nextFinding_);
    if (!experimental) layout->addLayout(row);
    status_ = new QLabel(tr("Scan once to check all components. Select a component to read its report."));
    status_->setWordWrap(true);
    status_->setAlignment(Qt::AlignLeft | Qt::AlignTop);  // before a scan it is the only content: keep it under the button
    status_->setProperty("role", "muted");
    if (!experimental) layout->addWidget(status_);
    focus_ = new QComboBox;
    focus_->setEditable(true);
    focus_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    focus_->setMinimumContentsLength(12);
    focus_->setInsertPolicy(QComboBox::NoInsert);
    focus_->setAccessibleName(tr("Filter all reports"));
    focus_->lineEdit()->setPlaceholderText(tr("Filter all reports by CPU, PCI address or error code…"));
    focus_->lineEdit()->setClearButtonEnabled(true);
    if (!experimental) layout->addWidget(focus_);
    reports_ = new QStackedWidget;
    for (const Component &c : COMPONENTS) {
        auto *view = new DiagReportView;
        view->setCompact(true);
        view->setMessage(tr("Press Scan to read this boot's evidence."));
        views_ << view;
        reports_->addWidget(view);
        component_->addItem(tr(c.name), QString::fromLatin1(c.code));
        component_->setItemData(component_->count() - 1, QString::fromLatin1(c.code), Qt::ToolTipRole);
    }
    static constexpr const char *pictures[] = {"cores", "terminal", "memory", "link", "disk", "folder", "card", "display", "temp", "usb", "audio", "wifi", "chip"};
    if (experimental) {
        // The components stand around the emblem that scans them; before a scan one of them starts it with its report chosen.
        QList<std::pair<QString, QString>> subjects;
        for (int i = 0; i < component_->count(); ++i) {
            component_->setItemIcon(i, glyphs::icon(QString::fromLatin1(pictures[i])));
            subjects.append({QString::fromLatin1(pictures[i]), component_->itemText(i)});
        }
        deck_ = new healthboard::Deck(subjects, tr("Nothing scanned yet"), QString(), scan_);
        status_->setAlignment(Qt::AlignCenter);
        deck_->note()->hide();
        deck_->say(tr("Nothing scanned yet"), {});
        deck_->addStatus(status_);
        for (int i = 0; i < subjects.size(); ++i) {
            deck_->cells().at(i)->setCheckable(true);
            connect(deck_->cells().at(i), &QPushButton::clicked, this, [this, i] { choose(i); });
        }
        auto *page = new QWidget;
        auto *column = new QVBoxLayout(page);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(theme::GAP_S);
        // Guided checks has its group picker here; the board starts at the same height on both tabs.
        auto *lead = new QLabel(QCoreApplication::translate("DiagnosticsPage", "Scan this session for hardware and driver errors."));
        lead->setAlignment(Qt::AlignCenter);
        lead->setProperty("role", "muted");
        lead->setMinimumHeight(pageparts::HEAD_ROW + theme::GAP_S);
        column->addWidget(lead);
        column->addWidget(deck_, 5);
        // Under it the report of the chosen one, with the filter over all reports.
        auto *panel = new QFrame;
        panel->setObjectName(QStringLiteral("healthRail"));
        auto *inside = new QVBoxLayout(panel);
        inside->setContentsMargins(16, 10, 16, 10);
        inside->setSpacing(theme::GAP_S);
        filterRow->addWidget(component_);
        filterRow->addWidget(focus_, 1);
        filterRow->addWidget(nextFinding_);
        inside->addLayout(filterRow);
        inside->addWidget(reports_, 1);
        detail_ = panel;
        detail_->hide();
        detail_->setMinimumHeight(270);
        column->addWidget(detail_, 4);
        auto *scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setWidget(page);
        pageparts::even(scroll);
        layout->addWidget(scroll, 1);
    } else {
        delete filterRow;
        layout->addWidget(reports_, 1);
    }
    // Keep filters and export controls out of the way until there is evidence to inspect.
    reports_->hide();
    focus_->hide();
    component_->hide();
    if (!experimental) layout->setAlignment(Qt::AlignTop);
    connect(component_, &QComboBox::currentIndexChanged, reports_, &QStackedWidget::setCurrentIndex);
    if (deck_) connect(component_, &QComboBox::currentIndexChanged, this, [this] { syncDeck(); });
    connect(nextFinding_, &QPushButton::clicked, this, [this] {
        for (int step = 1; step <= component_->count(); ++step) {
            const int i = (component_->currentIndex() + step) % component_->count();
            if (views_.at(i)->report().verdict() >= diag::Level::Review) {
                component_->setCurrentIndex(i);
                break;
            }
        }
    });
    connect(scan_, &QPushButton::clicked, this, [this] { collect(); });
    // The filter applies at once; the setting is written when typing pauses, and on close.
    saveTimer_ = new QTimer(this);
    saveTimer_->setSingleShot(true);
    saveTimer_->setInterval(400);
    connect(saveTimer_, &QTimer::timeout, this, &HealthEvidencePage::saveFocus);
    savedFocus_ = guiIni().value(FOCUS_KEY).toString();
    focus_->setEditText(savedFocus_);
    applyFocus();
    connect(focus_, &QComboBox::currentTextChanged, this, [this] {
        applyFocus();
        saveTimer_->start();
    });
}

HealthEvidencePage::~HealthEvidencePage() { saveFocus(); }

void HealthEvidencePage::saveFocus() {
    saveTimer_->stop();
    const QString focus = focus_->currentText().trimmed();
    if (focus == savedFocus_) return;
    QSettings st = guiIni();
    st.setValue(FOCUS_KEY, focus);
    st.sync();
    if (st.status() == QSettings::NoError) {
        savedFocus_ = focus;
        return;
    }
    // Other QSettings objects share the pending write: put the stored value back. The next edit or closing the page retries.
    st.setValue(FOCUS_KEY, savedFocus_);
    status_->setText(tr("The report filter could not be saved. Check the configuration file permissions or free disk space."));
}

void HealthEvidencePage::applyFocus() {
    const QString filter = incidentfocus::filterFor(focus_->currentText());
    for (auto *v : views_) v->setFilterText(filter);
    status_->setToolTip(filter.isEmpty() ? QString() : tr("Reports filtered by the incident focus \"%1\".").arg(filter));
}

void HealthEvidencePage::collect() {
    if (busy_) return;
    busy_ = true;
    scan_->setEnabled(false);
    status_->setText(tr("Scanning the kernel log and device counters (read-only)…"));
    investigations::fetch(this, {QStringLiteral("diagnostics")}, [this](const QHash<QString, QJsonObject> &data, const QStringList &failed) {
        busy_ = false;
        scan_->setEnabled(true);
        if (!data.contains(QStringLiteral("diagnostics"))) {
            // Earlier results stay; an unreadable log is never shown as a clean one.
            status_->setText(tr("Scan not possible: %1").arg(failed.join(QStringLiteral("; "))));
            return;
        }
        display(data.value(QStringLiteral("diagnostics")));
    });
}

void HealthEvidencePage::display(const QJsonObject &r) {
    QHash<QString, QJsonObject> data{{QStringLiteral("diagnostics"), r}};
    for (int i = 0; i < views_.size(); ++i) views_[i]->setReport(investigations::reportFor(QLatin1String(COMPONENTS[i].code), data));
    // This scan's AER counters are the next scan's comparison point.
    const QString err = r.value(QStringLiteral("boot_id")).toString().isEmpty() ? QString() : diagsrc::saveJson(samplePath(), evidencereports::aerSample(r));
    status_->setText(tr("Boot %1 · %2 classified event(s) read (the newest 300 at most).%3")
                         .arg(r.value(QStringLiteral("boot_id")).toString().left(8)).arg(r.value(QStringLiteral("event_count")).toInt())
                         .arg(err.isEmpty() ? QString() : tr(" AER sample not saved: %1").arg(err)));
    // Suggestions for the focus from what this scan reported; the current focus is kept and re-applied.
    QString all;
    for (auto *v : views_) all += v->report().toText() + QLatin1Char('\n');
    {
        const QString keep = focus_->currentText();
        const QSignalBlocker block(focus_);
        focus_->clear();
        focus_->addItems(incidentfocus::candidates(all));
        focus_->setEditText(keep);
    }
    applyFocus();
    int first = -1, count = 0;
    for (int i = 0; i < views_.size(); ++i) {
        const bool review = views_[i]->report().verdict() >= diag::Level::Review;
        if (review) {
            if (first < 0) first = i;
            ++count;
        }
        const QString name = tr(COMPONENTS[i].name);
        component_->setItemText(i, review ? tr("%1 · Review").arg(name) : name);
    }
    if (first >= 0 && views_.at(component_->currentIndex())->report().verdict() < diag::Level::Review)
        component_->setCurrentIndex(first);
    layout()->setAlignment(Qt::Alignment());
    component_->show();
    focus_->show();
    reports_->show();
    nextFinding_->setVisible(count > 1);
    if (!deck_) return;
    detail_->show();
    int messages = 0, read = 0;
    bool attention = false;
    for (int i = 0; i < views_.size(); ++i) {
        const auto &report = views_.at(i)->report();
        const int open = report.count(diag::Level::Review) + report.count(diag::Level::Attention);
        messages += open;
        const auto level = report.verdict();
        if (level != diag::Level::Unknown) ++read;
        attention |= level == diag::Level::Attention;
        auto *cell = deck_->cells().at(i);
        if (level == diag::Level::Attention) cell->setResult(tr("%1 to review").arg(open), theme::DANGER);
        else if (level == diag::Level::Review) cell->setResult(tr("%1 to review").arg(open), theme::WARN);
        else if (level == diag::Level::Ok) cell->setResult(tr("Clean"), theme::OK);
        else cell->setResult(level == diag::Level::Unknown ? tr("Not available") : diag::levelName(level), theme::FG_DIM);
    }
    deck_->seal()->setMark(attention ? healthboard::Mark::Problem : messages ? healthboard::Mark::Watch : read ? healthboard::Mark::Look : healthboard::Mark::Unknown);
    deck_->say(messages == 1 ? tr("1 finding to review") : messages ? tr("%1 findings to review").arg(messages)
               : read ? tr("Nothing to review") : tr("No component could be read"), {});
    status_->setText(tr("%1 of %2 components read").arg(read).arg(views_.size()) + QStringLiteral(" · ") + status_->text());
    syncDeck();
}

void HealthEvidencePage::choose(int component) {
    component_->setCurrentIndex(component);
    if (detail_->isHidden()) collect();
    syncDeck();
}

void HealthEvidencePage::syncDeck() {
    const bool open = !detail_->isHidden();
    for (int i = 0; i < deck_->cells().size(); ++i) deck_->cells().at(i)->setChecked(open && i == component_->currentIndex());
}
