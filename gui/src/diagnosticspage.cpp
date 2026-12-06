#include "diagnosticspage.h"

#include "advancedhealth.h"
#include "bootpage.h"
#include "healthevidence.h"
#include "lazywidget.h"
#include "privileged.h"
#include "theme.h"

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
    tabs_->addTab(boots_, tr("Boot History"));
    // Built when first opened (a few hundred widgets, no background duty): see HealthTab.
    tabs_->addTab(new LazyWidget([] { return new HealthEvidencePage; }), tr("This Boot"));
    tabs_->addTab(findings_, tr("Findings"));
    tabs_->setTabToolTip(Boots, tr("Every boot: how it ended, its kernel events and faults, the curves in effect, crash records and patterns."));
    tabs_->setTabToolTip(ThisBoot, tr("The running boot's own evidence, per component: machine checks, kernel, memory, PCIe, storage, file systems, GPUs, thermal and power, USB, audio, radios, firmware and drivers."));
    tabs_->setTabToolTip(Findings, tr("Checks that compare boots and versions (did an update make things worse?), plus NVMe, USB, sleep and GPU memory checks."));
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

void DiagnosticsPage::showTab(Tab tab) { tabs_->setCurrentIndex(tab); }

int DiagnosticsPage::tabForKey(const QString &key) {
    if (key == QLatin1String("boot")) return Boots;
    if (key == QLatin1String("evidence")) return ThisBoot;
    if (key == QLatin1String("investigations")) return Findings;
    return -1;
}

QString DiagnosticsPage::tabTitle(int tab) const { return tabs_->tabText(tab); }
