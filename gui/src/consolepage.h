#pragma once
// Health → Maintenance → Console: what consolelog keeps — each program Centurion started in this session, the
// request it was given, what it printed and how it ended, and Centurion's own messages — newest at the bottom, as
// a terminal shows it. A search bar marks every match and steps through them (Enter / Shift+Enter, Ctrl+F).
// The view holds rendered lines while on screen. The console log owns the session history.
#include <QWidget>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QTimer;

class ConsolePage : public QWidget {
    Q_OBJECT
public:
    explicit ConsolePage(QWidget *parent = nullptr);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    /// Appends the lines added since the last pull; follows the end if the view was at the end.
    void pull();
    /// Marks every match of the search and shows "n / total".
    void highlight();
    /// Selects the next (or previous) match after the current one, wrapping around.
    void find(bool backward);

    QPlainTextEdit *view_ = nullptr;
    QLineEdit *search_ = nullptr;
    QLabel *matches_ = nullptr;
    QTimer *rehighlight_ = nullptr;  // new lines while a search is shown: count them again, once per burst
    quint64 lastSeq_ = 0;
    quint64 viewSeq_ = 0;
    int selectionAnchor_ = 0, selectionPosition_ = 0;
    int scrollPosition_ = -1;  // -1 follows the newest line
};
