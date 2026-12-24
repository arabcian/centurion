#pragma once
// Health → Boot history: every boot Centurion has seen — how it ended (clean / unclean / running),
// its kernel events, the CPU / GPU curve states in effect — plus the pstore records a crash left
// behind, the last saved kernel-log lines of an unclean boot and, for the previous boot, the
// flight recorder's last minutes of sensor readings (flight.rs, written by centurion-boot-guard).
//
// All the assembling is done by `health-reader {"op":"boots"}` (crates/centurion-helpers/src/boothist.rs,
// read-only, silent polkit action); this page only shows it. One call when the page is first shown,
// on Refresh, and once at start-up for HealthTab's "previous session ended unexpectedly" band —
// no periodic process spawns. *Archive and clear pstore…* runs `tune-helper {"op":"pstore_clear"}`
// after a confirmation; the flight recorder's interval runs `tune-helper {"op":"flight_interval"}`.
#include <QElapsedTimer>
#include <functional>
#include <QJsonObject>
#include <QSet>
#include <QWidget>
#include "bootmodel.h"

class QComboBox;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QSplitter;
class QTreeWidget;
namespace bootwidgets { class Calendar; class Rows; }
namespace verdict { class Strip; }

class BootPage : public QWidget {
    Q_OBJECT
public:
    explicit BootPage(QWidget *parent = nullptr);
    void reload();
    /// Marks these boots (their ids) in the list, selects the first and says why: a finding about them was clicked.
    void highlightBoots(const QStringList &bootIds, const QString &why);

Q_SIGNALS:
    /// After every load: the boot before this one ended unexpectedly (empty id: it did not).
    void previousUnclean(const QString &bootId, qint64 endTime);
    /// "Kernel log of this boot": the saved kernel log filtered to one boot (its full UUID).
    void openKernelLog(const QString &bootId);

protected:
    void showEvent(QShowEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;

private:
    void apply(const QJsonObject &r);
    void showDetail();
    void clearPstore();
    void setFlightInterval();
    static int flightInterval();
    static QString logPath();
    static QStringList kernelLogTail(const QString &bootId, int lines);
    /// Hides rows the filter box leaves out (all / unclean / with events / with a curve).
    void applyFilter();
    /// Tints the highlighted rows (and shows the bar above the list); `select`: also selects the first of them.
    void applyHighlight(bool select);
    /// Patterns across all recorded boots: how often each curve state ended uncleanly, session lengths.
    QString patterns(bool everyCurve) const;   // false: only the curves flagged red (the on-screen summary)
    /// What changed from the boot recorded before `boot` (curves, events), as text lines.
    QString comparedWithPrevious(const QJsonObject &boot) const;
    QString compareBoots(const QJsonObject &before, const QJsonObject &after) const;
    bool uniqueBootPrefix(const QString &id) const;
    void compareSelectedBoots();
    void saveReport();
    /// The records of one boot as text ("" = the pstore records without a boot): Copy details, the classic page.
    QString detailText(const QString &id) const;
    QString currentBoot() const;

    // Experimental: the same data as pictures and sentences (bootwidgets.h).
    void buildStudio(class QVBoxLayout *root, QWidget *panel, QWidget *left, QWidget *keys, QWidget *right);
    void showTotals();
    void showStrip();
    void showStory();
    void arrangeStudio();
    /// A load that failed: said on the page, what was read before stays.
    void complain(const QString &why);
    bool studio_ = false;
    QList<bootmodel::Boot> boots_;
    QString complaint_;
    QList<QLabel *> tiles_;
    class QFrame *listCard_ = nullptr, *storyCard_ = nullptr, *calendarCard_ = nullptr;
    QWidget *tileRow_ = nullptr;
    QLabel *empty_ = nullptr;      // no boot was recorded yet
    QLabel *noMatch_ = nullptr;
    QScrollArea *story_ = nullptr;
    QSplitter *split_ = nullptr;
    bootwidgets::Calendar *calendar_ = nullptr;
    bootwidgets::Rows *rows_ = nullptr;
    verdict::Strip *strip_ = nullptr;
    QPushButton *stripKey_ = nullptr;
    std::function<void()> stripAction_;
    std::function<void(double)> cleanRing_;

    QLabel *info_;
    QTreeWidget *list_;
    QPlainTextEdit *detail_;
    QPushButton *bClear_;
    QComboBox *interval_;
    QComboBox *filter_ = nullptr;
    QLabel *patterns_ = nullptr;
    QPushButton *bKlog_ = nullptr;
    QPushButton *compare_ = nullptr;
    QJsonObject data_;
    QElapsedTimer age_;
    bool busy_ = false;
    bool restoringWorkspace_ = false;
    QString savedBoot_;
    QSet<QString> highlight_;
    QString highlightWhy_;
    bool selectHighlight_ = false;   // a highlight arrived before the list did: select its first boot once the list is built
    QFrame *highlightBar_ = nullptr;
    QLabel *highlightText_ = nullptr;
};
