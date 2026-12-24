#pragma once
// The Experimental window: a lit backdrop under every page and a top bar whose page keys stand in the exact
// centre. Presentation only; MainWindow owns the pages, the actions and the hardware gates behind them.
#include <QFrame>
#include <QList>
#include <QPixmap>
#include <QString>

class QHBoxLayout;
class QLabel;
class QPushButton;
class QToolButton;

namespace shell {

/// Paints the window's backdrop: a dark (or light) ground with soft pools of the page's colours at the sides,
/// above and below. Mirrored left to right. Worked out once per page colour, size and palette, then copied.
class Backdrop final : public QWidget {
    Q_OBJECT
public:
    using QWidget::QWidget;
    void setPage(const QString &page);
    const QString &page() const { return page_; }
protected:
    void paintEvent(QPaintEvent *event) override;
    void hideEvent(QHideEvent *event) override;
private:
    QString page_;
    QPixmap scene_;
    quint64 revision_ = 0;
};

/// Brand and health at the left, the page keys in the middle, state chips and round tool keys at the right.
/// As the window narrows, words give way in a fixed order; every key stays, with its name as tooltip.
class TopBar final : public QFrame {
public:
    explicit TopBar(QWidget *parent = nullptr);
    static constexpr int HEIGHT = 64;
    void setModel(const QString &model);
    /// Parts of the three groups, in their order from left to right.
    void addState(QPushButton *chip);
    void addTool(QWidget *key);
    void setNavigation(const QList<QPushButton *> &keys);
    QPushButton *healthChip() const { return health_; }
    /// The names of the pages, or their pictures only (Ctrl+B). A narrow window drops the names by itself.
    void setNamesWanted(bool on);
    void refit();
    QSize minimumSizeHint() const override { return {480, HEIGHT}; }
    QSize sizeHint() const override { return {1200, HEIGHT}; }
protected:
    bool event(QEvent *event) override;
private:
    void apply(int level);
    int navWidth() const;
    QStringList parts() const;
    QWidget *left_, *right_;
    QFrame *nav_;
    QHBoxLayout *navRow_, *rightRow_;
    QLabel *model_;
    QWidget *words_;
    QPushButton *health_;
    QList<QPushButton *> keys_, states_;
    bool names_ = true, fitting_ = false;
    int level_ = -1;
    QStringList fitted_;
};

}  // namespace shell
