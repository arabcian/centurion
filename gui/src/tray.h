#pragma once
// System tray icon + menu — port of tray.py.
#include "notify.h"
#include <QIcon>
#include <QStringList>
#include <QSystemTrayIcon>
#include <QFileSystemWatcher>
#include <QTimer>

class MainWindow;
class QMenu;
class QuickPanel;
class TrayMenu;

QIcon appIcon();
QIcon sessionLockIcon(bool unlocked);
QIcon sceneMenuIcon();
/// The picture of a live lighting effect (a ReactiveLighting::sceneModes() id); none in Classic.
QIcon effectIcon(const QString &sceneMode);

class Tray : public QSystemTrayIcon {
    Q_OBJECT
public:
    explicit Tray(MainWindow *win);
    void toggleWindow();

private:
    void rebuild();
    void setUpMenu();
    /// The card did not come up: from now on the desktop draws the menu.
    void giveMenuToDesktop();
    void openCard();
    bool menuOpen() const;
    void addLightingMenu();
    bool claimCooldown();
    /// `image`: shown instead of the application's icon. `topic`: messages on the same one replace each other (default: the title).
    void notify(const QString &title, const QString &msg, const QList<NotifyAction> &actions = {}, const QImage &image = {},
                const QString &topic = {});
    /// The power mode changed. Quiet when a scene, a CO search or a calibration did it; a quick series (Fn+Q) is one message.
    void powerModeChanged(const QString &profile);
    void notifyPowerMode();
    /// The result of a scene, with its picture. It stands for the power mode the scene set, too.
    void notifyScene(const QString &name, const QString &title, const QString &msg, const QList<NotifyAction> &actions, int badge);
    /// notify() through the Health → Notifications settings (notifyprefs): hidden, held while a game runs, or shown.
    void gatedNotify(const QString &category, const QString &severity, const QString &title, const QString &msg,
                     const QList<NotifyAction> &actions = {});
    /// Sends the alerts held during a game as one summary, once no game session is left.
    void flushDeferred();
    /// Health → Cooling: one notification when the newest clean cooling test is overdue (at most once a week).
    void coolingReminder();
    /// Ryzen CO: notifies a write whose live readback was a mismatch or unavailable, whichever
    /// path sent it (ryzen-co-helper leaves the newest one in /run/centurion).
    void checkCoVerifyAlert();

    MainWindow *win_;
    QMenu *menu_;             // the entries
    QMenu *shell_ = nullptr;  // what the desktop is given: menu_ itself, or an empty menu that only reports the right click
    TrayMenu *card_ = nullptr;  // draws menu_ in the look of the application (Experimental, on Plasma)
    QTimer cardCheck_, cardRefresh_;
    QuickPanel *quick_ = nullptr;  // left click: Quick Settings
    Notifier *notifier_;
    bool cooldown_ = false;
    QTimer adminRelease_;       // drops the keyboard's administrator rights 1 minute after the menu closes
    bool adminFromTray_ = false;
    QTimer powerNotice_;
    QString powerShown_;  // the mode the user knows of
    quint64 deferredCount_ = 0;
    QStringList deferred_;  // first alerts shown in the post-game summary
    QTimer coVerifyPoll_;       // safety net; coVerifyWatch_ reports at once
    QFileSystemWatcher coVerifyWatch_;
    void watchCoVerify();
    qint64 coVerifySeen_ = -1;  // mtime of the alert already handled (or present at startup)
};
