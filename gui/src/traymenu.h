#pragma once
// The tray's right-click menu drawn by Centurion itself (Experimental, on Plasma): one card that shows a QMenu's
// entries page by page. Plasma draws a menu it gets over D-Bus in its own style (see Tray::setUpMenu).

#include "traypopup.h"

#include <QList>
#include <QPointer>

class QAction;
class QFrame;
class QHBoxLayout;
class QLabel;
class QMenu;
class QScrollArea;
class QVBoxLayout;

class TrayMenu final : public TrayPopup {
    Q_OBJECT
public:
    /// An action with FOOTER stands in the row of keys at the bottom; VALUE is the state shown at the right of an entry.
    /// An action with CLOSES opens or closes a window: the menu makes room for it. After any other it stays open.
    static constexpr const char *FOOTER = "trayFooter", *VALUE = "trayValue", *CLOSES = "trayCloses";

    /// `model` stays the owner of the entries and must be filled before popup().
    explicit TrayMenu(QMenu *model);
    void popup(const QPoint &anchor);
    /// `model` was filled anew while the card is open: the same page shows the new entries.
    void reload();

Q_SIGNALS:
    /// An entry acted and the menu is still open.
    void acted();

protected:
    void keyPressEvent(QKeyEvent *e) override;

private:
    /// The open page; nullptr when the entries no longer have it.
    QMenu *page() const;
    void open();
    void showState(const QMenu *menu);
    void activate(QAction *action);
    void back();
    void step(int by);

    QMenu *model_;
    QList<int> path_;  // the place of each submenu's entry, from the first page to the open one
    QWidget *backKey_;
    QLabel *mark_;
    QLabel *title_;
    QLabel *state_;
    QScrollArea *scroll_;
    QFrame *footer_;
    QHBoxLayout *footerRow_;
    QList<QWidget *> rows_;
};
