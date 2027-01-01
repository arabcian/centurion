#pragma once
// Experimental: the Wi-Fi Channel View. Every band as a chart of who takes which channels, a count per channel, one
// sentence that says what it means, and the same networks as a table. Shows what it is given; WifiTab reads and scans.
#include "wifichannels.h"

#include <QDialog>
#include <QHash>
#include <QRectF>
#include <QWidget>

class QCheckBox;
class QLabel;
class QPushButton;
class QStackedWidget;
class QTreeWidget;
namespace homeparts { class SegmentCombo; }
namespace pageparts { class ReadingTiles; }

/// The bands side by side, or one of them over the whole width.
class WifiChannelChart final : public QWidget {
    Q_OBJECT
public:
    explicit WifiChannelChart(QWidget *parent = nullptr);
    void setNets(const QList<wifichannels::Net> &nets);
    void setBand(int band);  ///< -1: all
    void select(const QString &key);
    /// "Your network shares its channels with 3 others. Fewest networks: channel 11 (1)."
    /// `most`: how many places it names before it only counts them.
    static QString sentence(const wifichannels::Summary &s, int band, int most = 2);
    QSize sizeHint() const override { return {1000, 380}; }
    QSize minimumSizeHint() const override;

Q_SIGNALS:
    void picked(const QString &key);

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *event) override;
    bool event(QEvent *event) override;

private:
    struct Shape { QRectF box; QString key, tip; };
    void paintBand(QPainter &p, const QRectF &area, int band);
    void paintLegend(QPainter &p, const QRectF &area) const;
    QString tipFor(const wifichannels::Net &n) const;
    const Shape *at(const QPointF &pos) const;

    QList<wifichannels::Net> nets_;
    QList<Shape> shapes_, cells_;  // where the last paint put the networks and the counts
    QString selected_;
    int band_ = -1;
};

class WifiChannelView final : public QDialog {
    Q_OBJECT
public:
    explicit WifiChannelView(QWidget *parent = nullptr);
    void setScan(const wifichannels::Scan &scan);
    static QString ageText(const wifiage::Age &age);

Q_SIGNALS:
    void refreshWanted();
    void rescanWanted();

private:
    void render();
    void fillTable(const QList<wifichannels::Net> &nets);

    wifichannels::Scan scan_;
    WifiChannelChart *chart_;
    QTreeWidget *table_;
    QStackedWidget *body_;
    QLabel *adapter_, *own_, *seen_, *read_, *emptyTitle_, *emptyText_, *note_;
    homeparts::SegmentCombo *bands_;
    QCheckBox *recent_, *details_;
    QPushButton *refresh_, *rescan_;
};
