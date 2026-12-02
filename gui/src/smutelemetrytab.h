#pragma once

#include <QWidget>
#include <array>

class QJsonObject;
class QBoxLayout;
class QFrame;
class QLabel;
class QProcess;
class QPushButton;
class QTableWidget;
class QTimer;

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
    void startStream();
    void stopStream();
    void streamFinished(QProcess *process, const QString &reason);
    void showSample(const QJsonObject &sample);
    void showStatus(const QString &message = {});

    QLabel *version_, *status_, *timestamp_;
    QFrame *liveIndicator_;
    QBoxLayout *powerAndClocks_;
    std::array<QLabel *, 5> summary_;
    QTableWidget *power_, *clocks_, *rails_, *cores_, *l3_;
    QPushButton *retry_;
    QTimer *freshness_;
    QProcess *stream_ = nullptr;
    bool closing_ = false;
    bool renew_ = false;
    QString helperError_, sampleVersion_;
    qint64 sampleMs_ = 0;
};
