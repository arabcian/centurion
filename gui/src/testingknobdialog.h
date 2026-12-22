#pragma once
#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QPushButton;
class QPlainTextEdit;
class QTimer;

class TestingKnobDialog : public QDialog {
    Q_OBJECT
public:
    TestingKnobDialog(const QString &section, QWidget *parent);
    void revoke();
    bool operationActive() const { return writing_; }

Q_SIGNALS:
    /// Compare the running value (A) with the edited one (B). `write` is the testing_write request for B.
    void compareRequested(const QJsonObject &write, const QString &setting, const QString &valueA, const QString &valueB);
    /// A driver option was written to Centurion's modprobe file ("" = no override).
    void nvidiaSaved(const QString &name, const QString &old, const QString &saved);

protected:
    void reject() override;

private:

    void refresh(const QString &selected = {}, const QString &confirmed = {});
    void showFields();
    void syncButtons();
    QJsonArray editedValues() const;
    void apply();
    void compare();
    QJsonObject writeRequest(const QJsonArray &values) const;
    /// testing_keep, testing_revert or testing_restore; the values come from root's journal.
    void control(const QString &op);
    void setTrial(const QJsonObject &trial);
    void updateTrial();
    void showPcieChange(const QJsonObject &operation);
    void showAspmChange(const QJsonObject &before, const QJsonObject &after);

    QString section_;
    QComboBox *target_;
    QLabel *status_;
    QLabel *hint_;
    QPushButton *apply_;
    QPushButton *compare_ = nullptr;
    QPushButton *undo_;
    QPushButton *refresh_;
    QFormLayout *form_;
    QCheckBox *observeTrace_ = nullptr;
    QPushButton *detailsButton_ = nullptr;
    QPlainTextEdit *details_ = nullptr;
    QList<QWidget *> inputs_;
    QJsonObject selected_;
    // The running trial. Root's own timer reverts it even without this window.
    QWidget *trialRow_;
    QLabel *trialText_;
    QPushButton *keep_, *revert_;
    QTimer *trialTimer_;
    QString trialId_;
    qint64 trialDeadline_ = 0;
    bool reading_ = false;
    bool writing_ = false;
    bool stale_ = false;
    bool allowed_ = true;
};
