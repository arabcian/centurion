#pragma once
namespace onscreen { class PollPause; }

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QStringList>
#include <QWidget>
#include <array>
#include <utility>

class QCheckBox;
class QGridLayout;
class QLabel;
class QProcess;
class QPushButton;
class QScrollArea;
class QTableWidget;
class QTimer;
class QVBoxLayout;

class SmuTelemetryTab : public QWidget {
    Q_OBJECT
public:
    explicit SmuTelemetryTab(QWidget *parent = nullptr);
    ~SmuTelemetryTab() override;
    // The raw PM table page. It shares this tab's helper stream, which runs
    // while either page is visible.
    QWidget *rawView() const { return rawView_; }

Q_SIGNALS:
    /// Experimental: PPT, TDC, EDC and THM of the newest sample, in the form of monitor_stream's limits; empty once
    /// they are no longer live.
    void limitsRead(const QJsonArray &limits);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    onscreen::PollPause *pause_ = nullptr;
    enum GroupId { Overview, Power, Breakdown, Rails, Voltages, Clocks, Cores, GroupCount };
    struct Group {
        QList<QWidget *> cards;
        QCheckBox *check = nullptr;
    };
    // One table row: a JSON path per numeric column ("" for none). A source
    // marks a candidate mapping and names where it comes from.
    struct Line {
        Line(QString label, QStringList paths, int decimals = 2, QString source = {}, double scale = 1)
            : label(std::move(label)), paths(std::move(paths)), decimals(decimals), source(std::move(source)),
              scale(scale) {}
        QString label;
        QStringList paths;
        int decimals;
        QString source;
        double scale;
    };
    struct Readout {
        GroupId group;
        QTableWidget *table;
        QList<Line> lines;
        bool limitBars = false;
    };
    struct Tile {
        QLabel *value;
        QString path, unit;
        int decimals;
    };

    void build();
    bool viewed() const;
    void updateStream();
    void startStream();
    void stopStream();
    void streamFinished(QProcess *process, const QString &reason);
    void showSample(const QJsonObject &sample);
    void showStatus(const QString &message = {});
    void refreshStatus();
    void render();
    void renderRaw();
    void updateGroups();
    void saveGroups() const;
    void reflow();
    void reflowRaw();

    std::array<Group, GroupCount> groups_{};
    QList<Readout> readouts_;
    QList<Tile> tiles_;
    QList<QWidget *> tileFrames_;
    std::array<QTableWidget *, 2> cores_{};
    std::array<QLabel *, 2> l3_{};
    QLabel *version_, *status_, *timestamp_, *rawInfo_, *rawStatus_;
    QWidget *live_, *rawView_;
    QGridLayout *tileGrid_;
    QVBoxLayout *cardRows_;
    QScrollArea *scroll_;
    QTableWidget *raw_;
    QList<QList<QWidget *>> layoutRows_;
    QPushButton *retry_, *rawRetry_;
    QTimer *freshness_;
    QProcess *stream_ = nullptr;
    bool built_ = false;
    bool closing_ = false;
    bool renew_ = false;
    QJsonObject lastSample_;
    QString helperError_, currentVersion_, sampleVersion_, sampleStatus_;
    qint64 sampleMs_ = 0;
    int tileColumns_ = 0, tileMinWidth_ = 0, rawGroups_ = 0, rawGroupWidth_ = 0;
};
