#pragma once
// The surface behind what the tray icon opens in Experimental (its menu): a card near the icon that a
// click beside it closes. On Wayland an application is not told where its icon is. A transparent surface over the whole
// screen is told the pointer, which is on the icon that was just clicked.

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

class QFrame;

class TrayPopup : public QWidget {
    Q_OBJECT
public:
    explicit TrayPopup(QFrame *card);
    /// Plasma, with the means to place a surface. Elsewhere the panel draws the menu.
    static bool supported();
    static constexpr int ICON_HALF = 12;  // of an icon in a usual panel
    /// `size` of the card, which starts at the left end of the icon and opens to the right, or as far left of that as the
    /// screen asks for. `anchor` is the middle of the icon on X11 and not used on Wayland.
    void popup(const QPoint &anchor, const QSize &size);
    /// The desktop has put it on the screen since popup().
    bool drawn() const { return drawn_; }
    /// Closed a moment ago, by the click on the icon that now arrives: it must not open again.
    bool justHidden() const { return hiddenAt_.isValid() && hiddenAt_.elapsed() < 400; }

Q_SIGNALS:
    void closed();

protected:
    bool event(QEvent *e) override;
    bool eventFilter(QObject *watched, QEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void paintEvent(QPaintEvent *) override { drawn_ = true; }  // only the card is drawn

    QFrame *card_;

private:
    void place(const QPoint &pointer);

    QSize size_;
    QTimer lost_;  // no pointer told: the middle of the screen
    QElapsedTimer hiddenAt_;
    bool overlay_ = false;
    bool placed_ = false;
    bool drawn_ = false;
};
