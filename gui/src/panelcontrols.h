#pragma once

#include <QDialog>
#include <QJsonObject>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSlider;
class QSpinBox;

class PanelControlsDialog : public QDialog {
    Q_OBJECT
public:
    explicit PanelControlsDialog(QWidget *parent = nullptr);

private:
    void updatePanel(const QJsonObject &state);
    void apply(const QStringList &args);

    QSlider *bright_;
    QLabel *brightValue_, *status_;
    QComboBox *rates_, *modes_, *hdr_, *wcg_, *colorProfile_;
    QDoubleSpinBox *scale_;
    QPushButton *setBright_, *setRate_, *setMode_, *setScale_, *setHdr_, *setWcg_, *setColorProfile_;
    QWidget *modeControls_;
};

class AudioControlsDialog : public QDialog {
    Q_OBJECT
public:
    explicit AudioControlsDialog(QWidget *parent = nullptr);

private:
    struct Controls {
        QWidget *row;
        QSpinBox *volume;
        QCheckBox *muted;
        QLabel *status;
    };
    void change(const QString &endpoint, const Controls &controls, const QStringList &args = {});
};
