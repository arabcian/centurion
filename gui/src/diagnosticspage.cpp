#include "diagnosticspage.h"
#include "glyphs.h"

#include "advancedhealth.h"
#include "bootpage.h"
#include "healthevidence.h"
#include "lazywidget.h"
#include "privileged.h"
#include "theme.h"
#include "runtimehealth.h"

#include <QFileInfo>
#include <QTabWidget>
#include <QVBoxLayout>

DiagnosticsPage::DiagnosticsPage(std::function<QString(const QString &)> targetLabel, QWidget *parent)
    : QWidget(parent) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    tabs_ = new QTabWidget;
    if (theme::experimentalEnabled()) tabs_->setDocumentMode(true);
    boots_ = new LazyWidget([this] {
        bootHistory_ = new BootPage;
        connect(bootHistory_, &BootPage::openKernelLog, this, &DiagnosticsPage::openKernelLog);
        connect(bootHistory_, &BootPage::previousUnclean, this, [this](const QString &id, qint64 endTime) {
            bootHistoryReceived_ = true;
            Q_EMIT previousUnclean(id, endTime);
        });
        return bootHistory_;
    });
    findings_ = new LazyWidget([this, targetLabel = std::move(targetLabel)]() mutable {
        auto *page = new AdvancedHealthPage;
        page->setTargetLabel(std::move(targetLabel));
        connect(page, &AdvancedHealthPage::openTarget, this, &DiagnosticsPage::openTarget);
        // "Review" on a finding opens Boot History with the matching boots highlighted.
        connect(page, &AdvancedHealthPage::showBoots, this, [this](const QStringList &ids, const QString &why) {
            showTab(Boots);
            static_cast<BootPage *>(boots_->content())->highlightBoots(ids, why);
        });
        return page;
    });
    tabs_->setObjectName(QStringLiteral("healthDiagnostics"));
    tabs_->setUsesScrollButtons(true);
    tabs_->addTab(findings_, tr("Guided checks"));
    tabs_->addTab(new LazyWidget([] { return new HealthEvidencePage; }), tr("This boot"));
    tabs_->addTab(new LazyWidget([] { return runtimeHealthPage(); }), tr("Live measurements"));
    tabs_->addTab(boots_, tr("Boot history"));
    glyphs::tabs(tabs_, {"checklist", "clock", "pulse", "history"});
    tabs_->setTabToolTip(Findings, tr("Choose a symptom or run a specific check using saved records."));
    tabs_->setTabToolTip(ThisBoot, tr("Scan this session for hardware and driver errors."));
    tabs_->setTabToolTip(Runtime, tr("Measure disk activity, delays, USB, Wi-Fi and audio while a problem occurs."));
    tabs_->setTabToolTip(Boots, tr("Review restarts, crashes and changes between boots."));
    connect(tabs_, &QTabWidget::currentChanged, this, [this] { Q_EMIT sectionChanged(currentKey()); });
    layout->addWidget(tabs_);
}

void DiagnosticsPage::loadBootSummary() {
    if (bootHistoryReceived_) return;
    if (bootHistory_) { bootHistory_->reload(); return; }
    const QString helper = privileged::helperPath(QStringLiteral("health-reader"));
    if (!QFileInfo(helper).isExecutable()) return;
    privileged::run(helper, {{QStringLiteral("op"), QStringLiteral("boots")},
                             {QStringLiteral("summary_only"), true}}, this, [this](const privileged::Result &r) {
        // A Boot History page opened while this was in flight may already have newer data.
        if (bootHistoryReceived_ || !r.ok() || !r.json.contains(QStringLiteral("previous_unclean"))) return;
        const auto boot = r.json.value(QStringLiteral("previous_unclean")).toObject();
        Q_EMIT previousUnclean(boot.value(QStringLiteral("boot")).toString(), boot.value(QStringLiteral("end")).toInteger());
    });
}

void DiagnosticsPage::startTriage(const QString &category) {
    static_cast<AdvancedHealthPage *>(findings_->content())->startTriage(category);
}

void DiagnosticsPage::showAdapterStability() {
    static_cast<AdvancedHealthPage *>(findings_->content())->showCheck(healthcenter::Section::PowerSleep, QStringLiteral("HC18"));
}

void DiagnosticsPage::showTab(Tab tab) { tabs_->setCurrentIndex(tab); }

int DiagnosticsPage::tabForKey(const QString &key) {
    if (key == QLatin1String("runtimehealth")) return Runtime;
    if (key == QLatin1String("boot")) return Boots;
    if (key == QLatin1String("evidence")) return ThisBoot;
    if (key == QLatin1String("investigations")) return Findings;
    return -1;
}

QString DiagnosticsPage::currentKey() const {
    switch (tabs_->currentIndex()) {
    case Boots: return QStringLiteral("boot");
    case ThisBoot: return QStringLiteral("evidence");
    case Runtime: return QStringLiteral("runtimehealth");
    default: return QStringLiteral("investigations");
    }
}

QString DiagnosticsPage::tabTitle(int tab) const { return tabs_->tabText(tab); }
