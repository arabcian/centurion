#pragma once
// Health → Problems → Diagnostics: what went wrong, in one place with three tabs instead of three pages.
//   Boot History — every boot, how it ended, its kernel events and faults (BootPage)
//   This Boot    — the running boot's own evidence, one sub-tab per component (HealthEvidencePage)
//   Findings     — checks that compare boots and versions, plus the occasional ones (AdvancedHealthPage)
// A finding about boots (Findings → "Review") opens Boot History with exactly those boots highlighted.
#include <QString>
#include <QWidget>
#include <functional>

class BootPage;
class LazyWidget;
class QTabWidget;

class DiagnosticsPage : public QWidget {
    Q_OBJECT
public:
    enum Tab { Boots = 0, ThisBoot = 1, Findings = 2 };
    explicit DiagnosticsPage(std::function<QString(const QString &)> targetLabel, QWidget *parent = nullptr);
    void loadBootSummary();
    void startTriage(const QString &category);
    void showTab(Tab tab);
    /// The tab an earlier page key ("boot", "evidence", "investigations") stands for; -1 for any other key.
    static int tabForKey(const QString &key);
    QString tabTitle(int tab) const;

Q_SIGNALS:
    void openTarget(const QString &target);
    void previousUnclean(const QString &bootId, qint64 endTime);
    void openKernelLog(const QString &bootId);

private:
    QTabWidget *tabs_;
    LazyWidget *boots_;
    LazyWidget *findings_;
    BootPage *bootHistory_ = nullptr;
    bool bootHistoryReceived_ = false;
};
