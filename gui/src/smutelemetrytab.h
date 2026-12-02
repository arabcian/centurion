#pragma once

#include <QJsonObject>
#include <QList>
#include <QWidget>
#include <array>

class QBoxLayout;
class QCheckBox;
class QGridLayout;
class QVBoxLayout;
class QLabel;
class QProcess;
class QPushButton;
class QTableWidget;
class QTimer;
class QToolButton;

class SmuTelemetryTab : public QWidget {
    Q_OBJECT
public:
    explicit SmuTelemetryTab(QWidget *parent = nullptr);
    ~SmuTelemetryTab() override;

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    enum GroupId { Overview, Power, Clocks, Rails, Cores, Raw, GroupCount };
    struct Group {
        QWidget *card;
        QWidget *body;
        QCheckBox *check;
        QToolButton *collapse;
    };

    void startStream();
    void stopStream();
    void streamFinished(QProcess *process, const QString &reason);
    void showSample(const QJsonObject &sample);
    void showStatus(const QString &message = {});
    void refreshStatus();
    void renderGroup(GroupId id);
    void updateGroups();
    void saveGroups() const;
    void reflow();

    std::array<Group, GroupCount> groups_{};
    QLabel *version_, *status_, *timestamp_, *rawNote_;
    QVBoxLayout *cardRows_;
    QGridLayout *readings_;
    QList<QList<GroupId>> layoutRows_;
    QBoxLayout *overviewLayout_, *coreLayout_;
    QWidget *live_;
    std::array<QWidget *, 5> summaryFields_;
    std::array<QLabel *, 5> summary_;
    std::array<QLabel *, 2> l3_;
    QTableWidget *power_, *clocks_, *rails_, *raw_;
    std::array<QTableWidget *, 2> cores_;
    QPushButton *retry_;
    QTimer *freshness_;
    QProcess *stream_ = nullptr;
    bool closing_ = false;
    bool renew_ = false;
    QJsonObject lastSample_;
    QString helperError_, currentVersion_, sampleVersion_, sampleStatus_;
    qint64 sampleMs_ = 0;
    int summaryWidth_ = 0;
    int summaryColumns_ = 5;
};
