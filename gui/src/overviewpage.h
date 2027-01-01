#pragma once
namespace onscreen { class PollPause; }
// Health → Overview: one card per health area, colored by its level, and the diagnostic report button.
// The read-only helper supplies the levels and the page applies saved reviews. It refreshes when
// shown, at startup, and after debounced kernel faults. CPU temperature uses the shared presentation
// service while this page is visible.
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>
#include <QPointer>
#include <QSet>
#include <memory>
#include "sysinfo.h"

class QAbstractItemModel;
class QTreeView;
class QTreeWidget;
class QComboBox;
class QGridLayout;
class QHBoxLayout;
class QLabel;
class QTimer;
class QPushButton;
class QScrollArea;
class QBoxLayout;
class QGroupBox;
class QVBoxLayout;
namespace healthboard { class Board; class Seal; }
namespace dials { class Ring; }
class QFrame;
class QFutureWatcherBase;
class QEvent;
class QHideEvent;

class OverviewPage : public QWidget {
    Q_OBJECT
public:
    explicit OverviewPage(QWidget *parent = nullptr, QWidget *navigation = nullptr);
    ~OverviewPage() override;
    void setKernelAvailable(bool available);
    /// The event list of Events & Alerts (newest first): shown live under the cards, nothing is read twice.
    void setEvents(QAbstractItemModel *events);
    void refresh();          // coalesce refresh requests while the helper is running
    void scheduleRefresh();  // a kernel fault arrived: refresh once the burst is over
    int worst() const { return worst_; }  // -1 no data, 0 ok, 1 watch, 2 attention
    /// The cards on screen, with saved reviews applied (empty before the first reading).
    QJsonArray cards() const;

Q_SIGNALS:
    /// A card's "Show" button: the Health sub-tab to open ("monitor", "boot", "battery", "cooling", "backup", "dgpu", "sleep").
    void openPage(const QString &target);
    /// Worst level of the cards: the Home badge and the tray entry follow it.
    void worstChanged(int level);
    /// "What is going wrong?": run guided triage (H18) for this category ("gpu", "sleep" …).
    void triage(const QString &category);

protected:
    void showEvent(QShowEvent *e) override;
    void hideEvent(QHideEvent *e) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QPointer<QWidget> navigation_;
    onscreen::PollPause *pause_ = nullptr;
    QFrame *buildVerdict(QVBoxLayout *&more);
    void buildTriageButton();
    void watchTemperature();
    void readTemperature();
    QFrame *buildAdvice();
    QHBoxLayout *buildAreaHeading();
    void buildDetailsFoot(QVBoxLayout *more);
    void startRefresh();
    void finishRefresh();
    void requestCards(quint64 generation, const QJsonObject &req, const QString &coverage);
    void onReply(const QJsonObject &r);
    void updateCards();
    void markReviewed(QJsonObject card);
    /// The finding was marked reviewed on its card, and can be opened again there.
    static bool canReopen(const QJsonObject &card);
    QPushButton *reviewButton(const QJsonObject &card);
    QPushButton *reopenButton(const QString &id);
    void undoReview(const QString &id);
    void rebuildCards(const QJsonArray &cards);
    void report();
    void layoutCards();
    void scheduleCardLayout();
    void showRecommendation(const QJsonArray &cards);
    void buildStudio(QVBoxLayout *root);          // Experimental: emblem, mirrored cards, what was checked
    QFrame *classicCard(const QJsonObject &card);
    QFrame *studioCard(const QJsonObject &card);  // Experimental: one area
    void placeStudio();
    void syncSeal();
    static QString levelWord(int level);
    static QString stateWord(const QJsonObject &card);  // the level, or that it was reviewed

    QGridLayout *grid_;
    QComboBox *areaFilter_;
    QLabel *empty_;
    QFrame *advice_;
    QPushButton *refreshButton_;
    int columns_ = 0;
    bool cardLayoutPending_ = false;
    QString checkedAt_;
    bool stale_ = false, kernelAvailable_ = false;
    bool cardsStale_ = false;  // the cards on screen were built while stale_ (each one carries the note)
    QLabel *sensorStatus_ = nullptr;
    QLabel *coverage_ = nullptr;  // Health Center features 5 and 47
    QTimer *sensorTimer_ = nullptr;
    std::unique_ptr<QObject> sensorContext_;
    bool sensorPending_ = false;
    std::optional<sysinfo::PresentationReading> lastCpuReading_;
    QLabel *summary_, *status_, *counts_ = nullptr, *recommendation_ = nullptr;
    QPushButton *recommendButton_ = nullptr;

    QScrollArea *scroll_ = nullptr;
    QTreeView *events_ = nullptr;
    QLabel *noEvents_ = nullptr;
    QList<QFrame *> cards_;
    healthboard::Board *board_ = nullptr;  // Experimental
    healthboard::Seal *seal_ = nullptr;
    QFrame *emblem_ = nullptr;
    QBoxLayout *halves_ = nullptr;
    dials::Ring *checkRing_ = nullptr;
    QWidget *checkList_ = nullptr;
    QGroupBox *recent_ = nullptr, *side_ = nullptr;
    QLabel *hint_ = nullptr;
    QPushButton *triage_ = nullptr, *tools_ = nullptr, *report_ = nullptr;
    QSet<QString> expanded_;
    QString recommendedTarget_;
    QJsonArray latestCards_;
    QTimer *debounce_;
    QJsonArray shown_;  // reviewed cards shared with the tray and D-Bus
    int worst_ = -1;
    quint64 requestedRefresh_ = 0, activeRefresh_ = 0;
    QFutureWatcherBase *discovery_ = nullptr;
    std::unique_ptr<QObject> helperContext_;
    bool foregroundRefresh_ = false;
    bool busy_ = false, refreshPending_ = false, reporting_ = false;
};
