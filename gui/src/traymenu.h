#pragma once
// The tray's right-click menu drawn by Centurion itself (Experimental, on Plasma): one card that shows a QMenu's
// entries page by page. Plasma draws a menu it gets over D-Bus in its own style; without one it asks the application.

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
    static constexpr const char *FOOTER = "trayFooter", *VALUE = "trayValue";

    /// `model` stays the owner of the entries and must be filled before popup().
    explicit TrayMenu(QMenu *model);
    void popup(const QPoint &anchor);

protected:
    void keyPressEvent(QKeyEvent *e) override;

private:
    void open(QMenu *menu);
    void activate(QAction *action);
    void back();
    void step(int by);

    QMenu *model_;
    QList<QPointer<QMenu>> path_;  // the open page is the last
    QWidget *backKey_;
    QLabel *mark_;
    QLabel *title_;
    QLabel *state_;
    QScrollArea *scroll_;
    QFrame *footer_;
    QHBoxLayout *footerRow_;
    QList<QWidget *> rows_;
};
