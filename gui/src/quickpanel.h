#pragma once
// Tray Quick Settings: a small panel on a left click of the tray icon with the
// everyday switches (power profile, scene, keyboard brightness, battery charge
// mode) and live readings, so they do not need the whole window.

#include <QFrame>
#include <QElapsedTimer>
#include <QTimer>

#include <functional>
#include <memory>

class HomeTab;
class MainWindow;
class QButtonGroup;
class QCheckBox;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QSlider;
class QVBoxLayout;
class TrayPopup;

class QuickPanel : public QFrame {
    Q_OBJECT
public:
    /// `claim` guards against stacked privileged writes (the tray's cooldown); `openWindow` shows the main window.
    QuickPanel(MainWindow *win, std::function<bool()> claim, std::function<void()> openWindow);
    /// Refreshes every control and shows near the tray on X11 or centered on Plasma with LayerShellQt.
    void popup(const QPoint &anchor);
    /// Hidden a moment ago: a click on the tray icon first takes the focus from the panel (which hides it),
    /// then arrives as the click; that click closed the panel and must not open it again.
    bool justHidden() const { return hiddenAt_.isValid() && hiddenAt_.elapsed() < 400; }
    void dismiss();

Q_SIGNALS:
    /// "Allow keyboard control…": the tray grants the rights and releases them a minute after the panel closes.
    void unlockRequested();
    void closed();

protected:
    bool event(QEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    class Meter;
    void refresh();
    /// The new look (Experimental): the card of the tray menu, one row per setting. Returns where a row's control goes.
    QHBoxLayout *settingRow(QVBoxLayout *column, QWidget *picture, const QString &name);
    void startLive();
    void refreshLimiter();
    void refreshLive();

#ifdef CENTURION_HOME_TEST
    friend struct HomeTabTest;
    explicit QuickPanel(HomeTab *home) : win_(nullptr), home_(home) {}
#endif
    MainWindow *win_;
    TrayPopup *host_ = nullptr;  // carries this card near the tray icon (Experimental, on Plasma)
    Meter *meters_[4] = {};  // CPU, GPU, power, battery
    bool fresh_ = false;     // Experimental
    HomeTab *home_;
    std::function<bool()> claim_;
    QButtonGroup *profiles_;
    QWidget *profileRow_;
    QComboBox *scene_ = nullptr;
    QSlider *brightness_ = nullptr;
    QPushButton *unlock_ = nullptr;
    QLabel *brightnessValue_ = nullptr;
    QCheckBox *longLife_ = nullptr;
    QLabel *cpu_;
    QLabel *gpu_;
    QLabel *power_;
    QLabel *battery_;
    QLabel *limiter_;
    QTimer liveTimer_;
    QElapsedTimer hiddenAt_;
    std::unique_ptr<QObject> liveSession_;
    bool liveBusy_ = false;
};
