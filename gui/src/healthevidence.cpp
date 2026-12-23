#include "healthevidence.h"
#include "glyphs.h"

#include "advancedhealth.h"
#include "diagreportview.h"
#include "diagsources.h"
#include "evidencereports.h"
#include "incidentfocus.h"
#include "privileged.h"
#include "theme.h"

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
    scan_ = new QPushButton(tr("Scan this boot"));
    glyphs::button(scan_, "lens");
    row->addWidget(scan_);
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
    layout->addLayout(row);
    status_ = new QLabel(tr("Scan once to check all components. Select a component to read its report."));
    status_->setWordWrap(true);
    status_->setAlignment(Qt::AlignLeft | Qt::AlignTop);  // before a scan it is the only content: keep it under the button
    status_->setProperty("role", "muted");
    layout->addWidget(status_);
    focus_ = new QComboBox;
    focus_->setEditable(true);
    focus_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    focus_->setMinimumContentsLength(12);
    focus_->setInsertPolicy(QComboBox::NoInsert);
    focus_->setAccessibleName(tr("Filter all reports"));
    focus_->lineEdit()->setPlaceholderText(tr("Filter all reports by CPU, PCI address or error code…"));
    focus_->lineEdit()->setClearButtonEnabled(true);
    layout->addWidget(focus_);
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
        // Before a scan the page shows what it covers, in rows of 4, 5 and 4: a component starts the scan with its report chosen.
        preview_ = new QWidget;
        auto *grid = new QGridLayout(preview_);
        grid->setContentsMargins(0, theme::GAP_XS, 0, 0);
        grid->setSpacing(theme::GAP_S);
        for (int c = 0; c < 20; ++c) grid->setColumnStretch(c, 1);
        for (int i = 0; i < component_->count(); ++i) {
            const auto picture = QString::fromLatin1(pictures[i]);
            component_->setItemIcon(i, glyphs::icon(picture));
            auto *card = new QPushButton(glyphs::icon(picture, glyphs::Engine::Tile), QString(component_->itemText(i)).replace(QLatin1Char('&'), QStringLiteral("&&")));
            card->setIconSize({30, 30});
            card->setMinimumHeight(52);
            card->setCursor(Qt::PointingHandCursor);
            connect(card, &QPushButton::clicked, this, [this, i] { component_->setCurrentIndex(i); collect(); });
            const int row = i < 4 ? 0 : i < 9 ? 1 : 2, at = i - (row == 0 ? 0 : row == 1 ? 4 : 9), span = row == 1 ? 4 : 5;
            grid->addWidget(card, row, at * span, 1, span);
        }
        grid->setRowStretch(3, 1);
        layout->addWidget(preview_, 1);
    }
    layout->addWidget(reports_, 1);
    // Keep filters and export controls out of the way until there is evidence to inspect.
    reports_->hide();
    focus_->hide();
    component_->hide();
    layout->setAlignment(Qt::AlignTop);
    connect(component_, &QComboBox::currentIndexChanged, reports_, &QStackedWidget::setCurrentIndex);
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
    if (preview_) preview_->hide();
    component_->show();
    focus_->show();
    reports_->show();
    nextFinding_->setVisible(count > 1);
}
