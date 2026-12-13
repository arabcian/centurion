#pragma once
// Tray Quick Settings: a small panel on a left click of the tray icon with the
// everyday switches (power profile, scene, keyboard brightness, battery charge
// mode) and a live line, so they do not need the whole window.

#include <QFrame>
#include <QElapsedTimer>
#include <QTimer>

#include <functional>

class MainWindow;
class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;

class QuickPanel : public QFrame {
    Q_OBJECT
public:
    /// `claim` guards against stacked privileged writes (the tray's cooldown); `openWindow` shows the main window.
    QuickPanel(MainWindow *win, std::function<bool()> claim, std::function<void()> openWindow);
    /// Refreshes every control and shows the panel next to `anchor` (global position of the click).
    void popup(const QPoint &anchor);
    /// Hidden a moment ago: a click on the tray icon first takes the focus from the panel (which hides it),
    /// then arrives as the click; that click closed the panel and must not open it again.
    bool justHidden() const { return hiddenAt_.isValid() && hiddenAt_.elapsed() < 400; }

Q_SIGNALS:
    /// "Allow keyboard control…": the tray grants the rights and releases them a minute after the panel closes.
    void unlockRequested();
    void closed();

protected:
    bool event(QEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    void refresh();
    void refreshLive();

    MainWindow *win_;
    std::function<bool()> claim_;
    QButtonGroup *profiles_;
    QWidget *profileRow_;
    QComboBox *scene_ = nullptr;
    QSlider *brightness_ = nullptr;
    QPushButton *unlock_ = nullptr;
    QLabel *brightnessValue_ = nullptr;
    QCheckBox *longLife_ = nullptr;
    QLabel *live_;
    QLabel *limiter_;
    QTimer liveTimer_;
    QElapsedTimer hiddenAt_;
    bool liveBusy_ = false;
};
