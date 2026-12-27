#pragma once
namespace onscreen { class PollPause; }
// Health → System Information: what this computer is, on one page. One card per area with its facts, a filter over all
// of them, the live readings, and from every card one click to the page or tool that has more. Read-only.
#include "systeminfo.h"

#include <QHash>
#include <QPointer>
#include <QWidget>
#include <functional>

class PageRefresh;
class QFrame;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QTimer;

class SystemInfoPage final : public QWidget {
    Q_OBJECT
public:
    /// `targetLabel` names a "page:…" / "tool:…" target, empty when this system does not have it.
    explicit SystemInfoPage(std::function<QString(const QString &)> targetLabel, QWidget *parent = nullptr);
    void refresh();
    /// Shows the sections (refresh() calls it with what it read).
    void present(const QList<systeminfo::Section> &sections);

Q_SIGNALS:
    void openTarget(const QString &target);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    onscreen::PollPause *pause_ = nullptr;
    struct Card { QFrame *frame = nullptr; QList<QWidget *> lines; QList<QLabel *> values; };
    QFrame *makeCard(const systeminfo::Section &section, Card *card);
    void updateLive();
    void applyFilter();
    void arrange();
    void copy();
    static systeminfo::Section displays();

    std::function<QString(const QString &)> targetLabel_;
    QList<systeminfo::Section> sections_;
    QHash<QString, Card> cards_;
    QScrollArea *scroll_ = nullptr;
    QWidget *board_ = nullptr;
    QGridLayout *grid_ = nullptr;
    QLineEdit *filter_ = nullptr;
    QLabel *empty_ = nullptr;
    QPushButton *copy_ = nullptr;
    QHash<QString, QLabel *> live_;
    QTimer *liveTimer_ = nullptr, *copied_ = nullptr;
    PageRefresh *visit_ = nullptr;
    int columns_ = 0;
    bool reading_ = false;
};
