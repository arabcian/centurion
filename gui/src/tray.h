#pragma once
// System tray icon + menu — port of tray.py.
#include "notify.h"
#include <QIcon>
#include <QSet>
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
    void addSceneMenu();
    void addPowerMenu();
    void addCpuProfiles(QMenu *menu, const QStringList &names, const char *area, const QString &title);
    void addCpuCurveMenu();
    void addUndervoltMenu();
    void addGpuCurveMenu();
    void addOptimizationsMenu();
    void addLightingMenu();
    void addFanMenu();
    void addHealthEntry();
    void addWindowEntries();
    // The constructor: what the tray listens to.
    void watchLightingAccess();
    void watchAlertFiles();
    void setUpQuickPanel();
    void watchPages();
    void watchScenes();
    /// The menu opens and closes: the keyboard's administrator rights taken from it end a minute after.
    void followMenu(QMenu *menu);
    enum class Lights { Keep, Off, On, Other };  // Other: the level is not known before the keyboard is read
    /// Turns the keyboard's lights on or off, first with administrator rights where they are missing.
    void switchLights(Lights to);
    /// Asks the keyboard again after an answer that could not be used.
    void readKeyboard();
    /// Does what switchLights() is waiting to do, once the keyboard can be written.
    void runLightSwitch();
    bool claimCooldown();
    /// Applies a saved NVIDIA profile and tells how it ended.
    void applyGpuProfile(const QString &title, const QString &name);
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
    Lights lightsWanted_ = Lights::Keep;
    QTimer powerNotice_;
    QString powerShown_;  // the mode the user knows of
    quint64 deferredCount_ = 0;
    QStringList deferred_;  // first alerts shown in the post-game summary
    QTimer coVerifyPoll_;       // safety net; coVerifyWatch_ reports at once
    QFileSystemWatcher coVerifyWatch_;
    void watchCoVerify();
    /// Tells what happened to the settings of Optimize while nobody looked: a scene or the start of the computer left
    /// some out, the guard or a trial took values back, the computer stopped during a trial.
    void checkTuneHistory();
    QFileSystemWatcher tuneWatch_;
    QTimer tuneSoon_;
    QSet<QString> tuneTold_;
    qint64 coVerifySeen_ = -1;  // mtime of the alert already handled (or present at startup)
};
