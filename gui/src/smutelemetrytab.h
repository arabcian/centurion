#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QWidget>
#include <array>
#include <map>
#include <vector>

class QBoxLayout;
class QCheckBox;
class QFrame;
class QLabel;
class QMenu;
class QProcess;
class QPushButton;
class QScrollArea;
class QTableWidget;
class QTimer;
class QToolButton;
class QVBoxLayout;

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
    struct Card {
        QString id, title;
        QFrame *frame;
        QWidget *body;
        QToolButton *fold;
    };

    void startStream();
    void stopStream();
    void streamFinished(QProcess *process, const QString &reason);
    void showSample(const QJsonObject &sample);
    void fill(const QJsonObject &sample);
    void showStatus(const QString &message = {});

    // Sensor groups: each one can be hidden or folded; the choice is kept in gui.ini.
    QVBoxLayout *addCard(const QString &id, const QString &title, bool candidate = false);
    void buildGroupMenu(QMenu *menu);
    bool shown(const QString &id) const { return !hidden_.contains(id); }
    void setShown(const QString &id, bool visible);
    void setFolded(const QString &id, bool folded);
    void saveGroups() const;
    void layoutCards(bool force = false);

    QLabel *version_, *status_, *timestamp_;
    QFrame *liveIndicator_, *strip_, *board_;
    QBoxLayout *columns_;
    QScrollArea *scroll_;
    std::array<QLabel *, 5> summary_;
    QTableWidget *power_, *clocks_, *rails_, *cores_, *l3_;
    QPushButton *retry_;
    QTimer *freshness_;
    QProcess *stream_ = nullptr;
    bool closing_ = false;
    bool renew_ = false;
    QString helperError_, sampleVersion_;
    qint64 sampleMs_ = 0;
    QJsonObject lastSample_;

    std::vector<Card> cards_;
    std::map<QString, QCheckBox *> toggles_;
    QSet<QString> hidden_, folded_;
    int columnCount_ = 0;
};
