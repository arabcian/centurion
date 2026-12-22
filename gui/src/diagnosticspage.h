#pragma once
// One entry point for symptom checks, evidence from this boot, live readings and boot history.
// Legacy page keys remain valid for shortcuts, favorites and history.
#include <QString>
#include <QWidget>
#include <functional>

class BootPage;
class LazyWidget;
class QTabWidget;

class DiagnosticsPage : public QWidget {
    Q_OBJECT
public:
    enum Tab { Findings, ThisBoot, Runtime, Boots };
    explicit DiagnosticsPage(std::function<QString(const QString &)> targetLabel, QWidget *parent = nullptr);
    void loadBootSummary();
    void startTriage(const QString &category);
    void showAdapterStability();  // HC18
    void showTab(Tab tab);
    /// The tab an earlier page key ("boot", "evidence", "investigations") stands for; -1 for any other key.
    static int tabForKey(const QString &key);
    QString currentKey() const;
    QString tabTitle(int tab) const;

Q_SIGNALS:
    void sectionChanged(const QString &key);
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
